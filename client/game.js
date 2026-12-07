const boardElement = document.querySelector('#board');
const feedbackElement = document.querySelector('#feedback');
const directionButtons = [...document.querySelectorAll('[data-direction]')];
let state = null;
let selectedDirection = 'up';
let requestInFlight = false;

function currentPlayer() {
  return state.players[state.currentPlayer];
}

function escapeHtml(text) {
  const element = document.createElement('span');
  element.textContent = text;
  return element.innerHTML;
}

function render() {
  if (!state) return;
  const active = currentPlayer();
  const isOver = state.winner >= 0;
  const isMyTurn = state.you === state.currentPlayer;
  document.querySelector('#turn-marker').textContent = isOver ? 'DUEL COMPLETE' :
    isMyTurn ? `${active.name.toUpperCase()} TO MOVE` : `WAITING FOR ${active.name.toUpperCase()}`;
  document.querySelector('#active-name').textContent = active.name;
  document.querySelector('#client-status').textContent =
    `You are ${state.players[state.you].name} · ${state.playersJoined}/2 players joined`;
  document.querySelector('#active-health').innerHTML = Array.from({ length: 3 }, (_, index) =>
    `<i class="health-pip ${index < active.hp ? 'filled' : ''}"></i>`).join('');
  document.querySelector('#active-mana').textContent = active.mana ? 'Ready' : 'Spent';
  document.querySelector('#active-actions').textContent = `${state.actionsLeft} / 3`;

  boardElement.innerHTML = '';
  for (let y = 0; y < state.verticalWalls.length; y++) {
    for (let x = 0; x < state.verticalWalls[y].length - 1; x++) {
      const tile = document.createElement('button');
      const playerIndex = state.players.findIndex((player) => player.x === x && player.y === y);
      const isHome = state.players.some((player) => player.homeX === x && player.homeY === y);
      const relic = state.relics.find((item) => item.available && item.x === x && item.y === y);
      tile.type = 'button';
      tile.className = `tile floor ${isHome ? 'home' : ''} ${!isOver ? 'current' : ''}`;
      tile.style.borderTop = state.horizontalWalls[y][x] ? '2px solid var(--wall)' : '2px solid transparent';
      tile.style.borderRight = state.verticalWalls[y][x + 1] ? '2px solid var(--wall)' : '2px solid transparent';
      tile.style.borderBottom = state.horizontalWalls[y + 1][x] ? '2px solid var(--wall)' : '2px solid transparent';
      tile.style.borderLeft = state.verticalWalls[y][x] ? '2px solid var(--wall)' : '2px solid transparent';
      tile.setAttribute('role', 'gridcell');
      tile.setAttribute('aria-label', `Cell at ${x + 1}, ${y + 1}${playerIndex >= 0 ? `, ${state.players[playerIndex].name}` : ''}${relic ? ', relic' : ''}`);
      tile.disabled = isOver;
      if (relic) tile.insertAdjacentHTML('beforeend', '<span class="relic-mark" aria-hidden="true">✦</span>');
      if (playerIndex >= 0) {
        const wizard = document.createElement('span');
        wizard.className = `wizard ${playerIndex === 0 ? 'aster' : 'bramble'}`;
        wizard.textContent = playerIndex === 0 ? 'A' : 'B';
        wizard.setAttribute('aria-hidden', 'true');
        tile.append(wizard);
      }
      tile.addEventListener('click', () => moveTo(x, y));
      boardElement.append(tile);
    }
  }

  document.querySelector('#player-list').innerHTML = state.players.map((player, index) => `
    <div class="score-row ${index === state.currentPlayer && !isOver ? 'active' : ''}">
      <span>${player.name}</span><small>${player.carried} carried</small><span class="score-value">${player.score} / 2</span>
    </div>`).join('');
  document.querySelector('#event-log').innerHTML = [...state.log].reverse().map((entry) => `<li>${escapeHtml(entry)}</li>`).join('');
  document.querySelector('#move-action').disabled = isOver || !isMyTurn || state.actionsLeft < 1;
  document.querySelector('#cast-action').disabled = isOver || !isMyTurn || state.actionsLeft < 1 || active.mana < 1;
  document.querySelector('#collect-action').disabled = isOver || !isMyTurn || state.actionsLeft < 1 || active.carried >= 2;
  document.querySelector('#deliver-action').disabled = isOver || !isMyTurn || state.actionsLeft < 1 || active.carried < 1 || active.x !== active.homeX || active.y !== active.homeY;
  document.querySelector('#end-turn').disabled = isOver || !isMyTurn;
  directionButtons.forEach((button) => button.classList.toggle('selected', button.dataset.direction === selectedDirection));

  const dialog = document.querySelector('#winner-dialog');
  if (isOver && !dialog.open) {
    document.querySelector('#winner-title').textContent = `${state.players[state.winner].name} prevails`;
    dialog.showModal();
  } else if (!isOver && dialog.open) {
    dialog.close();
  }
}

async function request(path, options = {}, quiet = false) {
  if (requestInFlight) return;
  requestInFlight = true;
  if (!quiet) feedbackElement.textContent = '';
  try {
    const response = await fetch(path, { ...options, headers: { 'Content-Type': 'application/json', ...options.headers } });
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || 'The action could not be completed.');
    state = result;
    if (quiet && feedbackElement.textContent === 'Connection lost. Retrying...') feedbackElement.textContent = '';
    render();
  } catch (error) {
    feedbackElement.textContent = quiet ? 'Connection lost. Retrying...' : error.message || 'Could not reach the game server.';
  } finally {
    requestInFlight = false;
  }
}

async function act(type, extra = {}) {
  await request('/api/action', { method: 'POST', body: JSON.stringify({ type, ...extra }) });
}

function moveTo(x, y) {
  if (!state || state.winner >= 0 || state.you !== state.currentPlayer) return;
  const player = currentPlayer();
  const dx = x - player.x;
  const dy = y - player.y;
  if (Math.abs(dx) + Math.abs(dy) !== 1) return;
  const direction = dx === 1 ? 'right' : dx === -1 ? 'left' : dy === 1 ? 'down' : 'up';
  act('move', { direction });
}

directionButtons.forEach((button) => button.addEventListener('click', () => {
  selectedDirection = button.dataset.direction;
  directionButtons.forEach((item) => item.classList.toggle('selected', item === button));
}));
document.querySelector('#move-action').addEventListener('click', () => act('move', { direction: selectedDirection }));
document.querySelector('#cast-action').addEventListener('click', () => act('cast', { direction: selectedDirection }));
document.querySelector('#collect-action').addEventListener('click', () => act('collect'));
document.querySelector('#deliver-action').addEventListener('click', () => act('deliver'));
document.querySelector('#end-turn').addEventListener('click', () => act('end'));
document.querySelector('#new-game').addEventListener('click', () => request('/api/reset', { method: 'POST' }));
document.querySelector('#play-again').addEventListener('click', () => {
  document.querySelector('#winner-dialog').close();
  request('/api/reset', { method: 'POST' });
});

request('/api/state');
window.setInterval(() => {
  if (!requestInFlight) request('/api/state', {}, true);
}, 1000);