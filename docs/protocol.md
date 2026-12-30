# MultiDiva protocol (v1)

WebSocket at `ws://<host>:3939/ws`, one JSON text message per frame:

```json
{ "type": "chat", "data": { "text": "hi" } }
```

Times are milliseconds. Unknown message types are ignored, so either side can add types later.

## Round start in practice

Rooms advertise support with `voteEnabled: true`. The host sends `session` with empty data. The server keeps the room in `lobby` and sends `room.selection` containing `serial`, `phase`, `remaining` in milliseconds, and `players` with `id`, `entered`, `chosen` and `locked` flags. Every reply includes the current `serial`. The server identifies players from their connections and ignores stale or duplicate choices.

| Phase | Duration | Client message | Behavior |
|---|---|---|---|
| `prepare` | Up to 45 s | `entered {serial,pv,title}` | Report the native song selector's initial highlight. The bot uses -1. Cancel if anyone fails to arrive. |
| `songs` | Up to 30 s | `vote {serial,pv,title}` | One ticket per nomination in join order. -1 or timeout passes. If everyone passes, use nonnegative initial highlights. |
| `spin` | 5 s | `charts {serial,mask,chart,modules?}` | The server sends `tickets` and a uniform zero-based `winner`. Report playable chart bits 0–4, the last difficulty and optionally six host module IDs. A zero or missing mask cancels the draw. |
| `difficulty` | Up to 15 s | `difficulty {serial,chart}` | Choose a playable chart from Easy (0) to Extra Extreme (4). On timeout use the nearest available chart to the last difficulty, breaking ties downwards. |

A departure during selection cancels it. New players can join after selection ends. The server sends a personalized `start` with `selected: true`, `pv`, `title`, `difficulty`, `edition` and optional host `modules`. Each client builds a local launch. Chart 4 maps to difficulty 3, edition 1. The room summary uses the host chart and each results row carries its own `chart`. The legacy `start` path still accepts a host launch block outside selection.

Every player's game (host included) then holds on NOW LOADING once the song is loaded and sends
`loaded`. When all players in the round have loaded, the server sends `go` and everyone starts at
the same moment. Players who leave or quit while loading don't block the others, and after 90 s
the server sends `go` anyway.

## Room lifecycle

```
lobby --(prepare, songs, spin, difficulty)--> playing --(everyone finished/left)--> lobby
```

- The first player in a room is the host. If the host leaves, the player who joined next becomes host.
- A new pick clears everyone's ready flag.
- While `playing`, players who join wait in the lobby state until the round ends.

## Client -> server

| type | data | notes |
|---|---|---|
| `hello` | `{name, version, steam?, avatar?, resume?, resumable?, noStart?}` | first message; server answers `welcome`. `steam`: Steam ID (decimal) for the Steam avatar. `avatar`: base64 PNG/JPEG (max 32 KB, 256x256) for players without one. `resume`: the `token` of a connection that dropped; if the server still holds that player's room slot, this connection takes it over (see below) |
| `join` | `{room}` | joins or creates the room (name 1-32 chars) |
| `leave` | `{}` | back to no room |
| `chat` | `{text}` | max 300 chars |
| `ready` | `{ready}` | lobby only |
| `skip` | `{}` | host only, while the round waits on the loading screen (after the host has loaded itself): the players still loading sit this round out and the countdown starts. Refused if nobody is being waited for |
| `mode` | `{mode}` | host only, lobby only: how the room ranks players, `"score"` (default) or `"accuracy"` (the completion percentage; the score breaks a tie). It changes the order of the live `scores`, of the `results` and of who gets a round win |
| `hover` | `{pv, title, difficulty?, edition?}` | host only, lobby only: the song highlighted in song select (`-1` = none), its title and the chart the host has selected for it (`difficulty` 0..3, `edition` 1 = the Extra chart); both optional, older clients send neither |
| `have` | `{pv, ok}` | whether this player has song `pv` (the room's `focus`); players without it sit the round out |
| `host` | `{id}` | host only: makes that player the host |
| `kick` | `{id}` | host only: removes that player (they get `kicked`; not a ban, they may join again). Counts as leaving during a round |
| `pick` | `{block, pv, difficulty, edition, title}` | host only, lobby only. `block` = base64 of the 276-byte launch block. Optional preview, clears ready flags |
| `start` | `{}` or pick data | host only. Needs a pick (or pick data in this message) and every connected player ready (host counts as ready). Sending pick data here does not clear ready flags. `force: true` skips the ready check (the host started anyway); the unready players get the song like the rest |
| `title` | `{title}` | host only: the current pick's song title, sent once the host's game shows it |
| `loaded` | `{}` | this player's song finished loading and is held on NOW LOADING |
| `score` | `{score, combo, completion, cool, fine, safe, sad, worst, started?}` | while playing, ~10 Hz. Live values. `started` (optional): the song is really playing (not still loading); the leaderboard shows a player who hasn't started 2 s after `go` as lagging |
| `finish` | `{result}` | song over. `result` = same fields as `score` plus `grade`, `maxCombo`, `failed` (bool) |
| `record` | `{round, score?, completion?}` | after `results`, boolean flags from the local game's score and completion record animations. The server associates these self-reported flags with the sender's finished, non-failed entry and ignores duplicates and stale rounds |

## Server -> client

| type | data | notes |
|---|---|---|
| `welcome` | `{id, version, token, server}` | your player id, the server release (`server`, e.g. `2.2.0`, shown in the client), and the session token to send as `hello.resume` after a dropped connection. A successful resume keeps both the id and token. A new token means a fresh session even if a restarted server reused the id |
| `room` | room state, see below | sent on every change |
| `chat` | `{from, name, text, system}` | `system` = server notices (joins, host changes) |
| `start` | `{block, pv, difficulty, edition, title}` | auto-start now |
| `countdown` | `{n}` | everyone has loaded (or the load timeout passed): `n` = 3, 2, 1, one step (0.5 s) apart, then `go`. Older clients ignore it and just start 1.5 s later |
| `go` | `{}` | the countdown is over: release the hold and play |
| `scores` | `{players: [{id, name, score, combo, completion, finished, failed?, loading?, lag?}]}` | ~10 Hz while playing, sorted by score. `loading`: still on the loading screen (before `go`). `lag`: after `go`, no live score for 2 s, or the song still isn't playing 2 s after `go` (`score.started`), or the connection is lost |
| `results` | `{round?, players: [{id, name, result, place}]}` | final standings in room ranking order. A positive round number enables record updates |
| `record` | `{round, id, score?, completion?}` | update just this player's personal best badges on the matching results screen, even if the native animations arrived separately |
| `kicked` | `{room}` | the host removed you; you are in no room now |
| `rooms` | `{rooms: [{name, host, players, playing}]}` | the open rooms, sent to players connected but in no room (after `welcome`, after leaving or a kick) and again ~150 ms after any room change; sorted by name |
| `error` | `{message}` | refused request, connection stays open (e.g. a room is full: 8 players max) |
| `ping` | `{}` | keepalive every 10 s; clients drop the connection after 30 s of silence |

Room state:

```json
{
  "name": "miku", "state": "lobby", "host": 1,
  "pick": { "pv": 54, "difficulty": 3, "edition": 0, "title": "Roshin Yukai" },
  "players": [ { "id": 1, "name": "Lemm", "ready": true, "playing": false, "loaded": false } ]
}
```

`pick` is `null` until the host picks. `playing` = in the current round. `hover` / `hoverTitle`: the host's highlighted song (`-1` = none). `hoverDifficulty` / `hoverEdition`: the chart the host selected for it (`-1` = unknown). `focus`: the song players report on with `have` (the hovered one in the lobby, else the pick); players who reported not having it carry `missing: true`. Names are unique per room (case-insensitive): a repeat is shown as `Name (2)`, `Name (3)`. Players whose connection dropped carry `away: true` while their slot is held. `wins` on a player is the rounds they won in this room (a round with at least two players, won by a player who did not fail; kept by name while the room exists) and `rounds` on the room how many such rounds were played. `mode` on the room is `"accuracy"` when the room ranks by accuracy (absent = by score). Players may also carry `steam` (Steam ID) and `avatar: true` (custom avatar at `GET /avatar/<id>`, same host as `/ws`).

## Dropped connections and resuming

If all members are away, the first player to join or resume becomes host. Only connected players can receive host. Players already away when a song starts keep their room slot and sit out that song, even on a forced start. A client resuming without a local launch sends `noStart: true` so it also sits out if the server sent `start` just before detecting the drop. A player already loading or playing resumes normally.

The server pings every connection at the WebSocket level (every 10 s, 10 s to answer); a peer that doesn't answer is dropped. A connection that ends without a close frame (network loss, killed app) doesn't remove a player whose `hello` said `resumable: true` at once: their room slot is held for 60 s as `away`, the host role passes to the next connected player, and a round goes on with their score and state kept. Sending `hello` with `resume` set to the `token` from their earlier `welcome` gives the new connection that slot (same `id`, name and round state); the server sends `welcome`, the current `room`, and `go` again if the loading barrier was released meanwhile. After the grace period, or if the player left with a close frame, the slot is freed as for a normal leave and `resume` is ignored (the `hello` is handled as a fresh one). A `join` without a token while an `away` player of the same name is in the room replaces that entry instead of getting a `Name (2)`. Clients that don't send `resumable` (older versions) are removed immediately when their connection ends, as before.
