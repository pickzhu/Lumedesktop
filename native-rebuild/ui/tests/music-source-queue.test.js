// The music page splits one host queue by account. A queued song therefore has
// to say whether it comes from the NAS, and that flag has to survive the page's
// strict host-message validation - a rejected state leaves the player showing
// "暂无播放" while the host keeps playing.
import test from 'node:test';
import assert from 'node:assert/strict';
import {validHostMessage} from '../bridge.js';
import {musicTrackIsNas, queueForSource} from '../music.js';

const local = {id: 'local-1', title: '我怀念的', artist: '孙燕姿', album: '', artwork: '', duration: 270, source: 'Z:\\music\\a.mp3'};
const nas = {id: 'local-2', title: '七里香', artist: '周杰伦', album: '', artwork: '', duration: 299, source: 'synology://music_2#mp3', nas: true};
const legacyNas = {id: 'local-14585539109110413680', title: '七里香', artist: '周杰伦', album: '', artwork: '', duration: 299};

const state = (queue, current) => ({
  version: 1, type: 'music-state', pageOpen: true, pageVisible: true, account: {signedIn: true}, error: '',
  status: 'playing', playing: true, session: 7, revision: 3, queue, current, currentIndex: 0,
  timeline: {position: 1, duration: 299}, repeat: 'none', shuffle: false, volume: 1, muted: false,
  capabilities: {canPrevious: false, canNext: true, canToggle: true, canSeek: true},
});

test('a nas-flagged track survives host-message validation', () => {
  assert.equal(validHostMessage(state([local, nas], nas)), true, 'nas flag must be part of the allowed track keys');
  assert.equal(validHostMessage({...state([local, nas], nas), queue: [{...nas, nas: 'yes'}]}), false, 'nas must stay boolean');
});

test('the queue is split by account', () => {
  const library = {nasActive: true, nasTracks: [nas, legacyNas]};
  assert.deepEqual(queueForSource(state([local, nas, legacyNas], nas), library).map(t => t.id), ['local-2', 'local-14585539109110413680']);
  assert.deepEqual(queueForSource(state([local, nas, legacyNas], local), {...library, nasActive: false}).map(t => t.id), ['local-1']);
  assert.equal(musicTrackIsNas(legacyNas, library), true, 'catalog ids identify rows from snapshots without the flag');
  assert.equal(musicTrackIsNas(local, library), false);
  assert.deepEqual(queueForSource(state([], null), library), [], 'an idle queue stays empty');
});
