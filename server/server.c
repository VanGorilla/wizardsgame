#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <stdint.h>
#include <pthread.h>
#include <unistd.h>

#define MAP_WIDTH 5
#define MAP_HEIGHT 5
#define PLAYER_COUNT 2
#define RELIC_COUNT 3
#define LOG_COUNT 8
#define REQUEST_CAPACITY 16384
#define RESPONSE_CAPACITY 8192

typedef struct {
    int x;
    int y;
    int hp;
    int score;
    int carried;
    int mana;
    int home_x;
    int home_y;
} Player;

typedef struct {
    int x;
    int y;
    int carrier;
    bool available;
} Relic;

typedef struct {
    Player players[PLAYER_COUNT];
    Relic relics[RELIC_COUNT];
    int current_player;
    int actions_left;
    int winner;
    char log[LOG_COUNT][128];
    int log_count;
} Game;

#define WALL_ROW_WIDTH (MAP_WIDTH * 2 + 1)
#define QUADRANT_WALLS_SIZE ((MAP_HEIGHT + 1) * MAP_WIDTH + MAP_HEIGHT * (MAP_WIDTH + 1))
static const unsigned char walls_q1[QUADRANT_WALLS_SIZE] = {
    1, 1, 0, 1, 1,
    1, 1, 0, 0, 0, 1,
    0, 0, 1, 0, 0,
    1, 0, 1, 0, 1, 1,
    1, 0, 0, 1, 0,
    0, 0, 0, 0, 0, 0,
    0, 1, 0, 0, 1,
    1, 1, 0, 1, 0, 1,
    0, 0, 1, 0, 0,
    1, 0, 0, 0, 1, 1,
    1, 1, 0, 1, 1
};

static const char *const player_names[PLAYER_COUNT] = {"Aster", "Bramble"};
static Game game;
static bool player_claimed[PLAYER_COUNT];
static pthread_mutex_t game_mutex = PTHREAD_MUTEX_INITIALIZER;

#define WS_CLIENT_CAPACITY 64
typedef struct {
    int fd;
    int player;
} WebSocketClient;
static WebSocketClient websocket_clients[WS_CLIENT_CAPACITY];
static pthread_mutex_t websocket_mutex = PTHREAD_MUTEX_INITIALIZER;

static uint32_t sha_rotate_left(uint32_t value, unsigned count) {
    return (value << count) | (value >> (32 - count));
}

static void sha1(const unsigned char *data, size_t length, unsigned char digest[20]) {
    uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe;
    uint32_t h3 = 0x10325476, h4 = 0xc3d2e1f0;
    uint64_t bit_length = (uint64_t)length * 8;
    size_t padded_length = (length + 9 + 63) & ~(size_t)63;
    unsigned char *block = calloc(padded_length, 1);
    if (!block) return;
    memcpy(block, data, length);
    block[length] = 0x80;
    for (int i = 0; i < 8; i++) block[padded_length - 1 - i] = (unsigned char)(bit_length >> (i * 8));

    for (size_t offset = 0; offset < padded_length; offset += 64) {
        uint32_t words[80];
        for (int i = 0; i < 16; i++) {
            size_t n = offset + (size_t)i * 4;
            words[i] = ((uint32_t)block[n] << 24) | ((uint32_t)block[n + 1] << 16) |
                       ((uint32_t)block[n + 2] << 8) | (uint32_t)block[n + 3];
        }
        for (int i = 16; i < 80; i++) {
            uint32_t value = words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16];
            words[i] = sha_rotate_left(value, 1);
        }
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5a827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
            else { f = b ^ c ^ d; k = 0xca62c1d6; }
            uint32_t temp = sha_rotate_left(a, 5) + f + e + k + words[i];
            e = d; d = c; c = sha_rotate_left(b, 30); b = a; a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    free(block);
    uint32_t hashes[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; i++) {
        digest[i * 4] = (unsigned char)(hashes[i] >> 24);
        digest[i * 4 + 1] = (unsigned char)(hashes[i] >> 16);
        digest[i * 4 + 2] = (unsigned char)(hashes[i] >> 8);
        digest[i * 4 + 3] = (unsigned char)hashes[i];
    }
}

static size_t base64_encode(const unsigned char *input, size_t length, char *output, size_t capacity) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t used = 0;
    for (size_t i = 0; i < length; i += 3) {
        if (used + 4 >= capacity) return 0;
        uint32_t value = (uint32_t)input[i] << 16;
        if (i + 1 < length) value |= (uint32_t)input[i + 1] << 8;
        if (i + 2 < length) value |= input[i + 2];
        output[used++] = alphabet[(value >> 18) & 63];
        output[used++] = alphabet[(value >> 12) & 63];
        output[used++] = i + 1 < length ? alphabet[(value >> 6) & 63] : '=';
        output[used++] = i + 2 < length ? alphabet[value & 63] : '=';
    }
    output[used] = '\0';
    return used;
}

static bool send_all_bytes(int fd, const void *data, size_t length) {
    const unsigned char *cursor = data;
    while (length > 0) {
        ssize_t sent = send(fd, cursor, length, 0);
        if (sent <= 0) return false;
        cursor += sent;
        length -= (size_t)sent;
    }
    return true;
}

static bool websocket_send_frame(int fd, unsigned char opcode, const char *payload, size_t length) {
    unsigned char header[10];
    size_t header_length;
    header[0] = (unsigned char)(0x80 | opcode);
    if (length < 126) {
        header[1] = (unsigned char)length;
        header_length = 2;
    } else if (length <= 65535) {
        header[1] = 126;
        header[2] = (unsigned char)(length >> 8);
        header[3] = (unsigned char)length;
        header_length = 4;
    } else {
        header[1] = 127;
        for (int i = 0; i < 8; i++) header[9 - i] = (unsigned char)(length >> (i * 8));
        header_length = 10;
    }
    if (!send_all_bytes(fd, header, header_length)) return false;
    return length == 0 || send_all_bytes(fd, payload, length);
}

static char *find_header(char *headers, const char *name) {
    size_t name_length = strlen(name);
    char *line = headers;
    while (line) {
        char *next = strstr(line, "\r\n");
        if (strncasecmp(line, name, name_length) == 0) {
            char *value = line + name_length;
            while (*value == ' ' || *value == '\t') value++;
                return value;
        }
        if (!next) break;
        line = next + 2;
    }
    return NULL;
}

static void add_log(const char *message) {
    if (game.log_count == LOG_COUNT) {
        memmove(game.log, game.log + 1, sizeof(game.log[0]) * (LOG_COUNT - 1));
        game.log_count--;
    }
    snprintf(game.log[game.log_count], sizeof(game.log[game.log_count]), "%s", message);
    game.log_count++;
}

static void reset_game(void) {
    memset(&game, 0, sizeof(game));
    game.players[0] = (Player){0, 0, 3, 0, 0, 1, 0, 0};
    game.players[1] = (Player){4, 4, 3, 0, 0, 1, 4, 4};
    game.relics[0] = (Relic){4, 0, -1, true};
    game.relics[1] = (Relic){0, 4, -1, true};
    game.relics[2] = (Relic){2, 2, -1, true};
    game.actions_left = 3;
    game.winner = -1;
    add_log("Aster and Bramble enter the labyrinth.");
}

static bool is_inside(int x, int y) {
    return x >= 0 && x < MAP_WIDTH && y >= 0 && y < MAP_HEIGHT;
}

static bool has_wall_between(int x, int y, int next_x, int next_y) {
    if (!is_inside(x, y) || !is_inside(next_x, next_y) ||
        abs(next_x - x) + abs(next_y - y) != 1) {
        return true;
    }

    size_t index;
    if (next_y < y) {
        index = (size_t)y * WALL_ROW_WIDTH + (size_t)x;
    } else if (next_y > y) {
        index = (size_t)(y + 1) * WALL_ROW_WIDTH + (size_t)x;
    } else if (next_x < x) {
        index = (size_t)y * WALL_ROW_WIDTH + MAP_WIDTH + (size_t)x;
    } else {
        index = (size_t)y * WALL_ROW_WIDTH + MAP_WIDTH + (size_t)next_x;
    }
    return walls_q1[index] != 0;
}

static int other_player(int player) {
    return 1 - player;
}

static void advance_turn(void) {
    game.current_player = other_player(game.current_player);
    game.actions_left = 3;
    game.players[game.current_player].mana = 1;
}

static void spend_action(void) {
    game.actions_left--;
    if (game.actions_left <= 0 && game.winner < 0) {
        advance_turn();
    }
}

static void escape_json(const char *input, char *output, size_t capacity) {
    size_t used = 0;
    for (const unsigned char *cursor = (const unsigned char *)input; *cursor && used + 2 < capacity; cursor++) {
        if (*cursor == '"' || *cursor == '\\') {
            output[used++] = '\\';
        }
        if (*cursor >= 32) {
            output[used++] = (char)*cursor;
        }
    }
    output[used] = '\0';
}

static void make_state_json(char *output, size_t capacity, int client_player) {
    size_t used = 0;
    int written = snprintf(output, capacity, "{\"horizontalWalls\":[");
    if (written < 0 || (size_t)written >= capacity) return;
    used = (size_t)written;

    for (int y = 0; y <= MAP_HEIGHT; y++) {
        written = snprintf(output + used, capacity - used, "%s[", y ? "," : "");
        if (written < 0 || (size_t)written >= capacity - used) return;
        used += (size_t)written;
        for (int x = 0; x < MAP_WIDTH; x++) {
            size_t index = (size_t)y * WALL_ROW_WIDTH + (size_t)x;
            written = snprintf(output + used, capacity - used, "%s%u", x ? "," : "", walls_q1[index]);
            if (written < 0 || (size_t)written >= capacity - used) return;
            used += (size_t)written;
        }
        written = snprintf(output + used, capacity - used, "]");
        if (written < 0 || (size_t)written >= capacity - used) return;
        used += (size_t)written;
    }

    written = snprintf(output + used, capacity - used, "],\"verticalWalls\":[");
    if (written < 0 || (size_t)written >= capacity - used) return;
    used += (size_t)written;
    for (int y = 0; y < MAP_HEIGHT; y++) {
        written = snprintf(output + used, capacity - used, "%s[", y ? "," : "");
        if (written < 0 || (size_t)written >= capacity - used) return;
        used += (size_t)written;
        for (int x = 0; x <= MAP_WIDTH; x++) {
            size_t index = (size_t)y * WALL_ROW_WIDTH + MAP_WIDTH + (size_t)x;
            written = snprintf(output + used, capacity - used, "%s%u", x ? "," : "", walls_q1[index]);
            if (written < 0 || (size_t)written >= capacity - used) return;
            used += (size_t)written;
        }
        written = snprintf(output + used, capacity - used, "]");
        if (written < 0 || (size_t)written >= capacity - used) return;
        used += (size_t)written;
    }
    written = snprintf(output + used, capacity - used, "],\"players\":[");
    if (written < 0 || (size_t)written >= capacity - used) return;
    used += (size_t)written;

    for (int i = 0; i < PLAYER_COUNT; i++) {
        Player *player = &game.players[i];
        written = snprintf(output + used, capacity - used,
            "%s{\"name\":\"%s\",\"x\":%d,\"y\":%d,\"hp\":%d,\"score\":%d,\"carried\":%d,\"mana\":%d,\"homeX\":%d,\"homeY\":%d}",
            i ? "," : "", player_names[i], player->x, player->y, player->hp,
            player->score, player->carried, player->mana, player->home_x, player->home_y);
        if (written < 0 || (size_t)written >= capacity - used) return;
        used += (size_t)written;
    }

    written = snprintf(output + used, capacity - used, "],\"relics\":[");
    if (written < 0 || (size_t)written >= capacity - used) return;
    used += (size_t)written;
    for (int i = 0; i < RELIC_COUNT; i++) {
        Relic *relic = &game.relics[i];
        written = snprintf(output + used, capacity - used,
            "%s{\"x\":%d,\"y\":%d,\"carrier\":%d,\"available\":%s}",
            i ? "," : "", relic->x, relic->y, relic->carrier, relic->available ? "true" : "false");
        if (written < 0 || (size_t)written >= capacity - used) return;
        used += (size_t)written;
    }

    written = snprintf(output + used, capacity - used,
        "],\"currentPlayer\":%d,\"actionsLeft\":%d,\"winner\":%d,\"you\":%d,\"playersJoined\":%d,\"log\":[",
        game.current_player, game.actions_left, game.winner, client_player,
        (int)player_claimed[0] + (int)player_claimed[1]);
    if (written < 0 || (size_t)written >= capacity - used) return;
    used += (size_t)written;
    for (int i = 0; i < game.log_count; i++) {
        char escaped[256];
        escape_json(game.log[i], escaped, sizeof(escaped));
        written = snprintf(output + used, capacity - used, "%s\"%s\"", i ? "," : "", escaped);
        if (written < 0 || (size_t)written >= capacity - used) return;
        used += (size_t)written;
    }
    snprintf(output + used, capacity - used, "]}");
}

static bool read_json_string(const char *json, const char *key, char *value, size_t capacity) {
    char needle[64];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    const char *cursor = strstr(json, needle);
    if (!cursor || !(cursor = strchr(cursor + strlen(needle), ':'))) return false;
    cursor++;
    while (*cursor == ' ' || *cursor == '\t') cursor++;
    if (*cursor++ != '"') return false;
    size_t length = 0;
    while (*cursor && *cursor != '"' && length + 1 < capacity) {
        if (*cursor == '\\' && cursor[1]) cursor++;
        value[length++] = *cursor++;
    }
    value[length] = '\0';
    return *cursor == '"';
}

static void send_response_with_headers(int client, int status, const char *status_text,
                                       const char *content_type, const char *extra_headers,
                                       const char *body, size_t body_length) {
    char header[512];
    int header_length = snprintf(header, sizeof(header),
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n%s\r\n",
        status, status_text, content_type, body_length, extra_headers);
    if (header_length <= 0 || (size_t)header_length >= sizeof(header)) return;
    (void)send(client, header, (size_t)header_length, 0);
    size_t sent = 0;
    while (sent < body_length) {
        ssize_t result = send(client, body + sent, body_length - sent, 0);
        if (result <= 0) break;
        sent += (size_t)result;
    }
}

static void send_response(int client, int status, const char *status_text,
                          const char *content_type, const char *body, size_t body_length) {
    send_response_with_headers(client, status, status_text, content_type, "", body, body_length);
}

static void send_json(int client, int status, const char *status_text, const char *body) {
    send_response(client, status, status_text, "application/json; charset=utf-8", body, strlen(body));
}

static void send_state(int client, int client_player, bool set_cookie) {
    char body[RESPONSE_CAPACITY];
    pthread_mutex_lock(&game_mutex);
    make_state_json(body, sizeof(body), client_player);
    pthread_mutex_unlock(&game_mutex);
    if (set_cookie) {
        char cookie_header[96];
        snprintf(cookie_header, sizeof(cookie_header),
            "Set-Cookie: wizard_player=%d; Path=/; HttpOnly; SameSite=Strict\r\n", client_player);
        send_response_with_headers(client, 200, "OK", "application/json; charset=utf-8", cookie_header, body, strlen(body));
    } else {
        send_json(client, 200, "OK", body);
    }
}

static int read_player_cookie(const char *request, const char *header_end) {
    const char *line = request;
    const char *key = "wizard_player=";
    size_t key_length = strlen(key);
    while (line < header_end) {
        const char *line_end = strstr(line, "\r\n");
        if (!line_end || line_end > header_end) break;
        if (strncasecmp(line, "Cookie:", 7) == 0) {
            const char *cursor = line + 7;
            while (cursor < line_end) {
                while (cursor < line_end && (*cursor == ' ' || *cursor == '\t' || *cursor == ';')) cursor++;
                const char *value_end = memchr(cursor, ';', (size_t)(line_end - cursor));
                if (!value_end) value_end = line_end;
                while (value_end > cursor && (value_end[-1] == ' ' || value_end[-1] == '\t')) value_end--;
                if ((size_t)(value_end - cursor) == key_length + 1 &&
                    strncmp(cursor, key, key_length) == 0 && cursor[key_length] >= '0' &&
                    cursor[key_length] < '0' + PLAYER_COUNT) {
                    return cursor[key_length] - '0';
                }
                cursor = value_end < line_end ? value_end + 1 : line_end;
            }
        }
        line = line_end + 2;
    }
    return -1;
}

static int claim_player(int requested_player, bool *new_cookie) {
    pthread_mutex_lock(&game_mutex);
    if (requested_player >= 0 && requested_player < PLAYER_COUNT) {
        *new_cookie = !player_claimed[requested_player];
        player_claimed[requested_player] = true;
        pthread_mutex_unlock(&game_mutex);
        return requested_player;
    }
    for (int i = 0; i < PLAYER_COUNT; i++) {
        if (!player_claimed[i]) {
            player_claimed[i] = true;
            *new_cookie = true;
            pthread_mutex_unlock(&game_mutex);
            return i;
        }
    }
    pthread_mutex_unlock(&game_mutex);
    return -1;
}

static bool serve_asset(int client, const char *path) {
    const char *filename = NULL;
    const char *content_type = NULL;
    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        filename = "client/index.html";
        content_type = "text/html; charset=utf-8";
    } else if (strcmp(path, "/style.css") == 0) {
        filename = "style/style.css";
        content_type = "text/css; charset=utf-8";
    } else if (strcmp(path, "/game.js") == 0) {
        filename = "client/game.js";
        content_type = "text/javascript; charset=utf-8";
    } else {
        return false;
    }

    FILE *file = fopen(filename, "rb");
    if (!file) return false;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    long length = ftell(file);
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    char *contents = malloc((size_t)length + 1);
    if (!contents) {
        fclose(file);
        return false;
    }
    size_t read_length = fread(contents, 1, (size_t)length, file);
    fclose(file);
    send_response(client, 200, "OK", content_type, contents, read_length);
    free(contents);
    return true;
}

static bool handle_action(int player_index, const char *body, char *error, size_t error_capacity) {
    char action[32];
    char direction[16];
    if (!read_json_string(body, "type", action, sizeof(action))) {
        snprintf(error, error_capacity, "Action type is missing.");
        return false;
    }
    if (game.winner >= 0) {
        snprintf(error, error_capacity, "The game is over. Start a new game to play again.");
        return false;
    }
    if (player_index != game.current_player) {
        snprintf(error, error_capacity, "It is not your turn.");
        return false;
    }

    int opponent_index = other_player(player_index);
    Player *player = &game.players[player_index];
    Player *opponent = &game.players[opponent_index];

    if (strcmp(action, "end") == 0) {
        advance_turn();
        char message[128];
        snprintf(message, sizeof(message), "%s ends the turn.", player_names[player_index]);
        add_log(message);
        return true;
    }
    if (strcmp(action, "move") == 0 || strcmp(action, "cast") == 0) {
        if (!read_json_string(body, "direction", direction, sizeof(direction))) {
            snprintf(error, error_capacity, "Choose a direction.");
            return false;
        }
        int dx = 0;
        int dy = 0;
        if (strcmp(direction, "up") == 0) dy = -1;
        else if (strcmp(direction, "down") == 0) dy = 1;
        else if (strcmp(direction, "left") == 0) dx = -1;
        else if (strcmp(direction, "right") == 0) dx = 1;
        else {
            snprintf(error, error_capacity, "That direction is not available.");
            return false;
        }

        if (strcmp(action, "move") == 0) {
            int x = player->x + dx;
            int y = player->y + dy;
            if (!is_inside(x, y) || has_wall_between(player->x, player->y, x, y) ||
                (opponent->x == x && opponent->y == y)) {
                snprintf(error, error_capacity, "That tile is blocked.");
                return false;
            }
            player->x = x;
            player->y = y;
            char message[128];
            snprintf(message, sizeof(message), "%s moves %s.", player_names[player_index], direction);
            add_log(message);
            spend_action();
            return true;
        }

        if (player->mana < 1) {
            snprintf(error, error_capacity, "Arc Spark is spent until your next turn.");
            return false;
        }
        int distance = -1;
        for (int step = 1; step <= 3; step++) {
            int previous_x = player->x + dx * (step - 1);
            int previous_y = player->y + dy * (step - 1);
            int x = player->x + dx * step;
            int y = player->y + dy * step;
            if (!is_inside(x, y) || has_wall_between(previous_x, previous_y, x, y)) break;
            if (opponent->x == x && opponent->y == y) {
                distance = step;
                break;
            }
        }
        if (distance < 0) {
            snprintf(error, error_capacity, "No opponent is in Arc Spark's clear line.");
            return false;
        }

        player->mana--;
        opponent->hp--;
        char message[128];
        snprintf(message, sizeof(message), "%s hits %s with Arc Spark.", player_names[player_index], player_names[opponent_index]);
        add_log(message);
        int pushed_x = opponent->x + dx;
        int pushed_y = opponent->y + dy;
        if (is_inside(pushed_x, pushed_y) &&
            !has_wall_between(opponent->x, opponent->y, pushed_x, pushed_y) &&
            !(player->x == pushed_x && player->y == pushed_y)) {
            opponent->x = pushed_x;
            opponent->y = pushed_y;
        }
        if (opponent->hp <= 0) {
            for (int i = 0; i < RELIC_COUNT; i++) {
                if (game.relics[i].carrier == opponent_index) {
                    game.relics[i].carrier = -1;
                    game.relics[i].x = opponent->x;
                    game.relics[i].y = opponent->y;
                    game.relics[i].available = true;
                }
            }
            opponent->carried = 0;
            opponent->hp = 3;
            opponent->x = opponent->home_x;
            opponent->y = opponent->home_y;
            snprintf(message, sizeof(message), "%s returns to their home after being struck down.", player_names[opponent_index]);
            add_log(message);
        }
        spend_action();
        return true;
    }

    if (strcmp(action, "collect") == 0) {
        if (player->carried >= 2) {
            snprintf(error, error_capacity, "You can carry at most two relics.");
            return false;
        }
        for (int i = 0; i < RELIC_COUNT; i++) {
            Relic *relic = &game.relics[i];
            if (relic->available && relic->x == player->x && relic->y == player->y) {
                relic->available = false;
                relic->carrier = player_index;
                player->carried++;
                char message[128];
                snprintf(message, sizeof(message), "%s gathers a relic.", player_names[player_index]);
                add_log(message);
                spend_action();
                return true;
            }
        }
        snprintf(error, error_capacity, "There is no relic on this tile.");
        return false;
    }

    if (strcmp(action, "deliver") == 0) {
        if (player->x != player->home_x || player->y != player->home_y || player->carried == 0) {
            snprintf(error, error_capacity, "Return to your home tile carrying a relic to deliver it.");
            return false;
        }
        int delivered = player->carried;
        for (int i = 0; i < RELIC_COUNT; i++) {
            if (game.relics[i].carrier == player_index) {
                game.relics[i].carrier = -1;
            }
        }
        player->carried = 0;
        player->score += delivered;
        char message[128];
        snprintf(message, sizeof(message), "%s delivers %d relic%s.", player_names[player_index], delivered, delivered == 1 ? "" : "s");
        add_log(message);
        if (player->score >= 2) {
            game.winner = player_index;
            snprintf(message, sizeof(message), "%s wins the labyrinth duel!", player_names[player_index]);
            add_log(message);
        } else {
            spend_action();
        }
        return true;
    }

    snprintf(error, error_capacity, "Unknown action.");
    return false;
}

static void broadcast_game_state(void) {
    pthread_mutex_lock(&websocket_mutex);
    for (int i = 0; i < WS_CLIENT_CAPACITY; i++) {
        if (websocket_clients[i].fd >= 0) {
            char body[RESPONSE_CAPACITY];
            make_state_json(body, sizeof(body), websocket_clients[i].player);
            websocket_send_frame(websocket_clients[i].fd, 1, body, strlen(body));
        }
    }
    pthread_mutex_unlock(&websocket_mutex);
}

static bool recv_exact(int fd, unsigned char *buffer, size_t length) {
    size_t received = 0;
    while (received < length) {
        ssize_t count = recv(fd, buffer + received, length - received, 0);
        if (count <= 0) return false;
        received += (size_t)count;
    }
    return true;
}

static void handle_websocket(int client, char *request, char *header_end) {
    char *key = find_header(request, "Sec-WebSocket-Key:");
    char *upgrade = find_header(request, "Upgrade:");
    if (!key || !upgrade) {
        send_json(client, 400, "Bad Request", "{\"error\":\"Invalid WebSocket handshake.\"}");
        return;
    }

    char key_value[128];
    size_t key_length = 0;
    while (*key && *key != '\r' && *key != '\n' && key_length + 1 < sizeof(key_value)) {
        key_value[key_length++] = *key++;
    }
    key_value[key_length] = '\0';
    while (key_length > 0 && key_value[key_length - 1] == ' ') key_value[--key_length] = '\0';

    static const char websocket_guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char combined[160];
    snprintf(combined, sizeof(combined), "%s%s", key_value, websocket_guid);
    unsigned char digest[20];
    sha1((unsigned char *)combined, strlen(combined), digest);
    char accept[40];
    base64_encode(digest, sizeof(digest), accept, sizeof(accept));

    char response[512];
    int length = snprintf(response, sizeof(response),
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: %s\r\n\r\n", accept);
    if (length <= 0 || (size_t)length >= sizeof(response) || !send_all_bytes(client, response, (size_t)length)) return;

    int player = read_player_cookie(request, header_end);
    if (player < 0) player = 0;
    pthread_mutex_lock(&websocket_mutex);
    int slot = -1;
    for (int i = 0; i < WS_CLIENT_CAPACITY; i++) {
        if (websocket_clients[i].fd < 0) { slot = i; websocket_clients[i].fd = client; websocket_clients[i].player = player; break; }
    }
    pthread_mutex_unlock(&websocket_mutex);
    if (slot < 0) return;

    char body[RESPONSE_CAPACITY];
    pthread_mutex_lock(&game_mutex);
    make_state_json(body, sizeof(body), player);
    pthread_mutex_unlock(&game_mutex);
    websocket_send_frame(client, 1, body, strlen(body));

    for (;;) {
        unsigned char first[2];
        if (!recv_exact(client, first, sizeof(first))) break;
        unsigned char opcode = first[0] & 0x0f;
        bool masked = (first[1] & 0x80) != 0;
        uint64_t payload_length = first[1] & 0x7f;
        if (payload_length == 126) {
            unsigned char extended[2];
            if (!recv_exact(client, extended, sizeof(extended))) break;
            payload_length = ((uint64_t)extended[0] << 8) | extended[1];
        } else if (payload_length == 127) {
            unsigned char extended[8];
            if (!recv_exact(client, extended, sizeof(extended))) break;
            payload_length = 0;
            for (int i = 0; i < 8; i++) payload_length = (payload_length << 8) | extended[i];
        }
        unsigned char mask[4] = {0};
        if (masked && !recv_exact(client, mask, sizeof(mask))) break;
        if (payload_length > REQUEST_CAPACITY) break;
        unsigned char *payload = payload_length ? malloc((size_t)payload_length) : NULL;
        if (payload_length && (!payload || !recv_exact(client, payload, (size_t)payload_length))) {
            free(payload);
            break;
        }
        if (masked) for (uint64_t i = 0; i < payload_length; i++) payload[i] ^= mask[i % 4];
        if (opcode == 0x8) break;
        if (opcode == 0x9) websocket_send_frame(client, 0xA, (const char *)payload, (size_t)payload_length);
        free(payload);
    }

    pthread_mutex_lock(&websocket_mutex);
    websocket_clients[slot].fd = -1;
    websocket_clients[slot].player = -1;
    pthread_mutex_unlock(&websocket_mutex);
}

static void handle_client(int client) {
    char request[REQUEST_CAPACITY];
    size_t received = 0;
    char *header_end = NULL;
    while (received + 1 < sizeof(request) && !header_end) {
        ssize_t count = recv(client, request + received, sizeof(request) - received - 1, 0);
        if (count <= 0) return;
        received += (size_t)count;
        request[received] = '\0';
        header_end = strstr(request, "\r\n\r\n");
    }
    if (!header_end) return;

    char *upgrade = find_header(request, "Upgrade:");
    char *websocket_key = find_header(request, "Sec-WebSocket-Key:");
    char *method_path = request;
    char parsed_method[8] = {0};
    char parsed_path[128] = {0};
    if (sscanf(method_path, "%7s %127s", parsed_method, parsed_path) == 2 &&
        strcmp(parsed_method, "GET") == 0 && strcmp(parsed_path, "/ws") == 0 &&
        upgrade && websocket_key) {
        handle_websocket(client, request, header_end);
        return;
    }

    size_t header_size = (size_t)(header_end + 4 - request);
    size_t body_size = 0;
    char *length_header = strstr(request, "Content-Length:");
    if (length_header && length_header < header_end) {
        body_size = (size_t)strtoul(length_header + strlen("Content-Length:"), NULL, 10);
    }
    if (body_size > sizeof(request) - header_size - 1) {
        send_json(client, 413, "Content Too Large", "{\"error\":\"Request body is too large.\"}");
        return;
    }
    while (received < header_size + body_size) {
        ssize_t count = recv(client, request + received, sizeof(request) - received - 1, 0);
        if (count <= 0) return;
        received += (size_t)count;
        request[received] = '\0';
    }

    char method[8] = {0};
    char path[128] = {0};
    if (sscanf(request, "%7s %127s", method, path) != 2) {
        send_json(client, 400, "Bad Request", "{\"error\":\"Malformed request.\"}");
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/state") == 0) {
        bool new_cookie = false;
        int player = claim_player(read_player_cookie(request, header_end), &new_cookie);
        if (player < 0) {
            send_json(client, 503, "Service Unavailable", "{\"error\":\"Both player slots are in use.\"}");
        } else {
            send_state(client, player, new_cookie);
        }
    } else if (strcmp(method, "GET") == 0) {
        if (!serve_asset(client, path)) {
            send_json(client, 404, "Not Found", "{\"error\":\"Not found.\"}");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/reset") == 0) {
        int player = read_player_cookie(request, header_end);
        if (player < 0) {
            send_json(client, 401, "Unauthorized", "{\"error\":\"Join the game before resetting it.\"}");
        } else {
            pthread_mutex_lock(&game_mutex);
            reset_game();
            broadcast_game_state();
            pthread_mutex_unlock(&game_mutex);
            send_state(client, player, false);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/action") == 0) {
        int player = read_player_cookie(request, header_end);
        char error[160];
        if (player < 0) {
            send_json(client, 401, "Unauthorized", "{\"error\":\"Join the game before taking an action.\"}");
        } else {
            pthread_mutex_lock(&game_mutex);
            bool action_succeeded = handle_action(player, header_end + 4, error, sizeof(error));
            if (action_succeeded) broadcast_game_state();
            pthread_mutex_unlock(&game_mutex);
            if (action_succeeded) {
                send_state(client, player, false);
            } else {
                char escaped[320];
                char response[400];
                escape_json(error, escaped, sizeof(escaped));
                snprintf(response, sizeof(response), "{\"error\":\"%s\"}", escaped);
                send_json(client, 400, "Bad Request", response);
            }
        }
    } else {
        send_json(client, 405, "Method Not Allowed", "{\"error\":\"Method or route not allowed.\"}");
    }
}

static void *client_thread(void *argument) {
    int client = *(int *)argument;
    free(argument);
    handle_client(client);
    close(client);
    return NULL;
}

int main(int argc, char **argv) {
    int port = 8080;
    if (argc > 1) {
        char *end = NULL;
        long requested = strtol(argv[1], &end, 10);
        if (!end || *end != '\0' || requested < 1 || requested > 65535) {
            fprintf(stderr, "Usage: %s [port]\n", argv[0]);
            return 1;
        }
        port = (int)requested;
    }

    signal(SIGPIPE, SIG_IGN);
    int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) {
        perror("socket");
        return 1;
    }
    int reuse = 1;
    (void)setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(server, (struct sockaddr *)&address, sizeof(address)) < 0 || listen(server, 16) < 0) {
        perror("bind/listen");
        close(server);
        return 1;
    }

    reset_game();
    for (int i = 0; i < WS_CLIENT_CAPACITY; i++) {
        websocket_clients[i].fd = -1;
        websocket_clients[i].player = -1;
    }
    printf("Wizard Game is listening on port %d (all network interfaces).\n", port);
    printf("Use http://127.0.0.1:%d locally or http://<this-computer-LAN-IP>:%d from another device.\n", port, port);
    fflush(stdout);
    for (;;) {
        int client = accept(server, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            continue;
        }
        int *client_argument = malloc(sizeof(*client_argument));
        if (!client_argument) {
            close(client);
            continue;
        }
        *client_argument = client;
        pthread_t thread;
        int thread_error = pthread_create(&thread, NULL, client_thread, client_argument);
        if (thread_error != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(thread_error));
            free(client_argument);
            close(client);
            continue;
        }
        pthread_detach(thread);
    }
}