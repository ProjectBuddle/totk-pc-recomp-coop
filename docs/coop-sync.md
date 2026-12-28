# Co-op sync

What the players of a co-op session share, who decides, how it travels and what ends it. The rules themselves are in the code named
here; this page says what they are meant to guarantee.

1. [The idea](#the-idea)
2. [Enemies](#enemies)
3. [Bosses](#bosses)
4. [The other systems](#the-other-systems)
5. [Joining, leaving, reconnecting](#joining-leaving-reconnecting)
6. [The protocol](#the-protocol)
7. [The numbers](#the-numbers)
8. [Testing](#testing)
9. [Defects found in the review for protocol 14](#defects-found-in-the-review-for-protocol-14)
10. [Known limits](#known-limits)

## The idea

Every player runs a whole game. Nothing is streamed; each game is told what the others know and shows it with its own actors.

- **One owner for each thing.** One game decides about it, the others show what that one says. Who it is follows from a rule every game
  works out the same way, never from who shouted last.
- **A stable name.** A placed thing is its placement hash, the same in every game. Anything else gets a key from the game that made it.
  Never an address: the game reuses those at once.
- **Results, not steps.** "Player 2 has dealt 38 in all" can be repeated, overtaken or doubled and is still right; "11 damage" cannot.
- **A defined end.** Killed, released, dropped or gone with its player: said by a line, and worked out by the others if that line's
  sender disappears.
- **Shown where it was a moment ago.** Poses carry their sender's clock. Each game estimates one clock per player and shows that player's
  things as far behind as their line needs, no more.
- **Peers are not trusted.** The relay checks that a line names its real sender. Each reader checks ids, counts, lengths, names and that
  every number is finite and possible before it reaches the game.

Not shared on purpose: the camera, menus, inventory, hearts, most sounds. Known exceptions: what a character says goes only to players
near enough; a placed weapon is each player's own, so everyone can take it once.

## Enemies

Rules: `runtime/coop_enemy.h` (no game, no network; `tests/coop_enemy_sim.c` runs whole sessions of it). Game side:
`runtime/coop_enemies.inc`.

| | |
|---|---|
| Shared | place, facing, life, defeat, brain verb and form, weapon, bow and shield with what is fused to them, shots, hits with their knock-back and elements |
| Name | a placed enemy: its placement hash and a generation (one more each time it comes back, so late lines of the last life can't touch the next). Any other: a number of its maker's |
| Owner | the higher (generation, epoch), then the lower player. The nearest player claims; within 60 m an owner keeps it; farther than that a player 5 m nearer for 3 s gets it. The owner hands it over with an offer that carries everything and keeps running it until the other's claim is heard. A game whose world stands still for 0.3 s (Game Over, a film, loading) gives its enemies away at once |
| Life | a base less the damage each player's game has dealt in all. Totals only grow, the larger one counts, so a hit counts exactly once however often it is said and life never comes back up. Only the owner may raise the base (the game healed it), with a version |
| Hits | an attack of a player's is played in every game that has the enemy, by the game's own damage step with no power (`E k`): it staggers, flies, freezes or burns there too. The damage goes by the totals. What isn't a player's own attack (burning, falls, blows between enemies, a device, a barrel or a build, which every game has) counts only in the owner's game |
| Shown | the owner's poses, 50 to 500 ms behind as the line needs, carried on for at most 150 ms when they are late, eased back after |
| Ends | killed (`E x k`, repeated until every player confirmed), released (its game no longer has it: a player near it goes on with it, else the copy goes), dropped (it was another enemy's twin). An owner that is here but silent about it for 4 s has lost it |
| Traffic | full state on change and once a second, else only poses while it moves: 30 a second within 30 m or in a fight, 15 within 80 m, 4 beyond, at most 48 kB/s, the longest waiting first. Only to players in range on the same map |

The copy's own brain keeps running: it is what plays the walking, the attack and the reactions. It takes its owner's verb and form, its
body (all of its ragdoll while it is limp) is held at the owner's place after every physics step, and what its weapon or arrow does counts only against this game's own Link.

What happens when:

| | |
|---|---|
| A line is lost or late | poses: the next one is as good. Everything else is said again until it is confirmed, or with the next full state |
| Two players hit at once, or both strike the last blow | each total counts; the base is used up once; one defeat, counted by the game that ran it |
| The owner walks away, warps, changes the map | an offer, then the nearest player's claim. Nobody near: released |
| The owner dies or loads a save | its world stands still: its enemies are given away; after the reload it shows the others' |
| The owner's connection breaks | its enemies are free at once (`g l` from the relay); the nearest claims with the life it knew |
| A player joins | placed enemies beaten so far, then the full state of everything near; it claims nothing for 3 s |
| A player comes back | as a join: the others' word on every enemy wins over what this game went on with alone; what nobody runs goes on with the life it has here |
| Blood Moon | every placed enemy's generation goes up |
| An address is reused | a new number, or a new generation: nothing of the last one stays |
| A shrine, a single-player area | not shared as beaten; each game its own |

## Bosses

The 82 names in `coop.c` `kBossActors`. Each player's game runs its own fight; the life is one (the same totals as any enemy's), so all
fights go through the phases that hang on life at the same moment and end together, and each player gets the defeat, the reward and the
quest step from their own game.

Place and attacks stay local. A boss is several actors held together by its own scripts (parts, weak points, an arena); a copy pulled
to another game's place gets stuck in moves that wait for a place or a part of its own. Hits on a boss are not played in the others'
games for the same reason: a stagger there would come at the wrong moment of another pattern.

## The other systems

Read in the review; *sound* means no way was found by which it stays wrong.

| System | Owner and name | Lines | Ends / recovers | Verdict |
|---|---|---|---|---|
| Player figures (`coop_player.c`, `coop_peer.inc`) | each player, by id | `P` 60/s, `W` on change and regularly | lines stop: the figure freezes, then goes | **fixed**: names of clothes and weapons, bow charge, battery and a glider's bones were taken unchecked |
| Moved things (`coop_phys2.inc`) | who holds it, else whose game moved it, else the lower id; placement hash or key | `y` 60/s while it moves, once at rest; `z` a push; `y e` its end; `y s` where it lies | owner leaves: it falls where it is; a joiner is told where everything lies | **fixed**: a joiner kept things that had been moved before in their old place |
| Things made in play (`coop_spawn.inc`) | its maker; a key | `w +` every 2 s, `w -` | gone with its maker's word | **fixed**: anybody could remove another's |
| Glue and holds (`coop_glue.inc`, `coop_hold.inc`, `coop_build.h`) | a build has one owner; bonds have versions | `g` | `g l` frees a leaver's holds, bonds are said again | sound; its clock is now the same as the enemies' |
| Devices (`coop_devices2.inc`) | who switched it last | `v`, `V`; "on" every 3 s | switched off, or its owner's word | sound |
| Triggers (`coop_triggers.inc`) | each player says what is on in their game | `T`; "on" every 5 s | off when nobody says on | **fixed**: a leaver's triggers stayed on in the other guests' games |
| Dropped items (`coop.c`, "shared dropped items") | who dropped it; picking up is asked and granted | `i`, every second while it lies | an offer 4 s old is gone; a grant 5 s old is free again | **fixed**: names of other players and wild numbers were taken |
| Breakables | none needed: broken once is broken | `b`; staying ones kept for joiners | Blood Moon for those the game brings back | sound (numbers checked now) |
| Travelers, clock, weather, Blood Moon, rests | the reference: the hosting game, or on a server the player who is there longest | `C`, `K`, `r`, `c` | the next reference carries on from the last one's numbers | sound (numbers checked now) |
| Progress, counters, pins, stamps, items of the story (`coop_progress.c`) | the last change; counters are sums | `G N M Q S A` | a snapshot at the join; a reload puts the shared state back | **fixed**: pins and stamps took any number |
| Quest rewards (`coop_rewards.c`) | who finished the quest | `q`, one id per finish | a ledger: paid once, tried again until it fits | **fixed**: any item and amount was paid and written down |
| Cutscenes, dialogue (`coop_cutscene.c`, `coop_dialogue.c`) | each player | `e`, `d` | `e t` and `d e` from the relay for a leaver | **fixed**: a state just heard could be thrown away as old |
| Pause, slow motion (`coop_pause.c`, `coop_time.c`) | none: in company the world goes on | none | alone again: the game's own behaviour | sound |
| Battery (`coop_peer.inc`) | each player, or the reference for the shared pool | `k` | a leaver's share is gone with them | **fixed**: any guest could set the shared pool, to any number |
| Death and reloads | each player | none | see "Enemies"; moved things are said again after the reload | **fixed** for enemies and moved things |
| Single-player areas (`coop_solo.inc`) | the host's or server's list | `a` | local while a player is inside | sound |
| Beaten placed enemies | whoever beat it | `D` | Blood Moon | **fixed**: what a player had beaten before co-op was gone for them and there for the others, who then fought it invisibly |

## Joining, leaving, reconnecting

A joining game says its version first and is told its number, the reference and everything that lasts: progress, pins and stamps, beaten
enemies, broken things, active triggers and the areas (from the hosting game, or from the server's catch-up). What lives is said again
by its owner soon after: enemies, things made in play, items on the ground, glue, devices that are on.

Where moved things lie is said once more by the game that looks after them (`y s`), 2 s after somebody joined. If two games differ, what
was moved in this session wins over what is left from an earlier one, then the lower player (`cb_said_again`).

A connection that breaks is noticed by either side after at most 10 s in which nothing is taken, usually at once. The guest tries
again every second. In between it is alone: others' holds and triggers are let go, enemies it needs are its own. After it came back it
has a new number; nothing under the old one counts any more.

## The protocol

Text lines over TCP, one connection per guest, all through the relay (`coop_relay.c`: in the hosting game, or `totk-coop-server`). Both
sides must have the same version (`COOP_PROTO` in `coop_relay.h`, which also has the history); another is refused at the join.

**Queues** (`coop_outbox.h`). Each connection has one. A *pose* takes the place of the one still waiting for the same thing, so a slow
line holds one pose per thing, never seconds of old ones. Everything else is kept in order and never dropped; a player for whom 8 MiB of
it pile up is disconnected and gets everything anew.

**To whom.** *All*: every other player. *Map*: those on the same map, or whose map isn't known. *Named*: the line's own list.

| Line | Says | Class | To |
|---|---|---|---|
| `~proto`, `~world`, `~save` | version; a server's world id; from older guests, skipped | kept | relay |
| `I`, `X` | your number and the version; refused, and why | kept | one |
| `c` | who the reference is, its Blood Moons and rests, how many players | kept | all |
| `P` | a player: clock, place, animation, skeleton, horse, glider | pose | all |
| `W` | name, clothes, character, equipment | kept | all |
| `B`, `f` | which map; which ground (surface, sky, Depths) | kept | all |
| `E s`, `E h` | an enemy, everything; the same as an offer | pose (`s`) / kept (`h`) | named |
| `E p` | an enemy's place | pose | named |
| `E x` | an enemy's end | kept | named |
| `E b` | a later base, to an owner that took over with an older one | kept | named |
| `E k` | how a player's attack landed | kept | named |
| `H` | all damage a player dealt to an enemy | pose (the newest total) | named |
| `F` | what flies off or hangs on an enemy | pose | all |
| `j s`, `j p`, `j e` | an enemy's shot: fired, where, ended | kept, pose, kept | all |
| `D` | a placed enemy is beaten (`r`: long ago) | kept | all |
| `y`, `y e`, `y s` | a moved thing's place; its end; where it lies, for a joiner | pose, kept, kept | all |
| `z` | a push on somebody else's thing | kept | all |
| `w +`, `w -`, `w =` | a thing made in play: there, gone; the name of what is held | kept | all |
| `g + - h c s l` | glue, unglue, a hold, the shared clock, glue strings, a player left | kept | all |
| `v`, `V` | a device by key; by placement | kept | all |
| `T` | a trigger's output | kept | all |
| `i ..` | dropped items: offered, claimed, granted, taken, thrown, broken | kept | map |
| `b ..` | breakables: broken, staying, without a key, back again | kept | all |
| `O U R J` | things by the older object sync, where the newer one is off | kept | map |
| `G`, `G!`, `G?` | a progress value; the snapshot is whole; send me yours | kept | all |
| `N`, `S`, `A`, `M`, `Q`, `q` | counters, Sage's Wills, story items, stamps, pins, quest rewards | kept | all |
| `C`, `K`, `r` | clock; weather and travelers; a rest | kept | all; `r` to the reference |
| `e ..`, `d ..` | cutscenes, films and skip votes; what a character says | kept | all; `d` map |
| `k` | battery (`k s`, the shared pool: from the reference only) | kept | all |
| `a` | single-player areas | kept | all |

The fields are written out at the top of the file that owns a line: `coop_enemy.h`, `coop_build.h`, `coop_shots.inc`, `coop_player.c`,
`coop_relay.h`, `coop_relay.c` ("the catch-up cache"), `coop.c` (items, breakables).

## The numbers

`coop_sync_log = 10` in `totk.ini` (or `TOTK_COOP_SYNC_LOG=10`) writes every 10 s, in each game:

    sync: 10.0 s: out B14 E2442 .. = 44435 B/s; in ..; 3 old poses replaced unsent, 0 bytes waiting
    sync: player 0's enemies: error 0.02 m middle, 0.12 95%, 0.42 worst over 1145 placements; 0 snaps; 0 owner changes, 0 ms double; 0 stale copies removed; hits 2 sent, 2 confirmed, 0 sent again; 0 lines refused

*error* is how far a copy stood from where it was put the frame before. *snaps* are corrections of more than 1.5 m. *double* is how long
two games ran the same enemy. *hits sent again* is normal on a bad line, *not confirmed* for long is not. *waiting* that keeps growing is
a line too slow for the session.

`TOTK_COOP_SYNC_TRACK=<ms>` also logs every near enemy's place; `tests/coop_track.py <log> <log> ..` lays the logs of games on one
machine side by side and measures what each player really saw.

## Testing

| | |
|---|---|
| `tests/coop_enemy_sim.c` (run by `coop_enemy_test.py`) | whole sessions of 2, 3 and 4 players against the real rules, hosting game and server, with delay, jitter, stalls, cuts, clocks minutes apart, and an hour of play |
| `tests/coop_units.c` | glue, holds, clocks, pauses, menus and other rules |
| `tests/coop_net_test.py`, `coop_protocol_test.py`, `coop_hosted_test.py` | relay, server, queues and refusals over real sockets |
| `tests/coop_bad_line.py` | a bad connection between two real games |

Test switches, read by a hosting or joined game: `TOTK_COOP_SPAWN` (an enemy with weapons in front of Link), `TOTK_COOP_TP` (put Link
somewhere and hold him there), `TOTK_COOP_TEST_HEARTS`, `TOTK_COOP_KILL_SELF`, `TOTK_COOP_BLOOD`. The top of `coop.c` lists them.

## Defects found in the review for protocol 14

Ordered by what they did to play. *Read*: found and confirmed in the code. *Seen*: also reproduced, in a test or between two games.

| | What players saw | Cause | Now |
|---|---|---|---|
| 1 | An enemy heals after a hit; two players' hits count once, or a late one kills the next enemy | hits were single amounts, unnumbered, dropped when a buffer was full, matched by address alone (seen) | totals per player, repeated until confirmed |
| 2 | An enemy flies away on the attacker's screen and stands unmoved on the owner's, metres apart for seconds | the hit's knock-back, stagger and elements only happened where it was struck (seen, 1.5 to 5 m) | every game plays the hit, and a copy that went limp is moved as a whole to where its owner's lies |
| 3 | Damage counted twice: an enemy's arrow or fire hurt other enemies in every game and each reported it | the gate that should stop copies' attacks covered only one of the game's two damage steps, the one most enemies don't use (seen); devices and barrels hit in every game too (read) | both covered; only a player's own attacks count away from the owner |
| 4 | Everything freezes for seconds, then rushes | on a slow line both sides waited in a blocking send, with old poses queued before everything else (seen) | nothing waits on a socket; a new pose replaces the old one |
| 5 | Enemies jump with three or more players | one clock for all senders, written by several threads (read) | a clock per player, under the lock |
| 6 | A respawned enemy with the dead one's life, place or behaviour | an enemy was its address (read) | placement or number, with a generation |
| 7 | An enemy that nobody runs any more stands around in the host's world | no end line, and the clean-up ran only in guests (read) | every end is said, and worked out if its sender is gone |
| 8 | Two games run the same enemy and pull it to and fro | each game guessed the owner from its own view (seen, 0.1 to 0.3 s) | claims with an epoch, hand-over by offer |
| 9 | All enemies near a dead player stand still for the others | their owner sat on the Game Over screen (seen) | given away after 0.3 s |
| 10 | Fighting an enemy the other can't see | beaten in one player's own save before co-op, so gone there (read) | what the session beat counts |
| 11 | The same few enemies never update in a big fight | sent in a fixed order into a buffer that fills (read) | the longest waiting first |
| 12 | A joining player finds moved things in their old place | the place at rest was said once, to whoever was there (read; seen working after the fix) | said again at each join |
| 13 | A door or lift stays as a player left it who is gone | guests kept a leaver's triggers (read) | let go in every game |
| 14 | A film's skip vote or a character's words missing | a state heard while the lock was taken could be older than the clock read before it (read) | time is taken under the lock |
| 15 | A copy stands still for 1.5 s after it appears; far copies jump 13 to 33 m | the wait for its body; poses sent too rarely without a word that it had moved on (seen) | looked for at once; an intended jump is marked |
| 16 | Traffic: 11 to 13 kB/s for each enemy | everything, 60 times a second, to everyone (seen) | about 0.5 to 2.5 kB/s in all with two players, 3 to 9 with three, in the same fights |
| 17 | A damaged or hostile line could move, remove or hurt things, or put a NaN into the game | numbers and names unchecked in many readers; the relay checked few senders (seen in tests) | every reader checks; the relay checks every line that names a sender |

The points the review started from: clock (5), address as identity (6), lost hits (1), no end (7), guessed ownership (8), starvation (11),
poses piling up (4), traffic and no map filter (16), full table with a log line per message, unchecked lines and cut lines taken as
whole (17). All were confirmed; the table now holds 256 enemies, a full one gives up an enemy that ended or that this game hasn't loaded, never one that is here.

## Known limits

- A knocked-down enemy is limp for a moment. Where it is comes from its owner, how it tumbles is each game's own physics.
- Bosses: place, attacks and target differ between players (above).
- A fire that burns only in one player's world (grass they lit) does not hurt an enemy another game runs. A burn's first tick within 0.25 s
  of an own hit can count in both.
- An enemy that lost or changed its weapon keeps the old one in games where its own twin was already loaded.
- What a moved placed thing does when its area is unloaded and loaded again in its owner's game is the game's own: it can go back to its
  first place there. The next join, reload or move settles it.
- Not looked at in play for want of a way to stage them unattended: Gloom Hands, riding enemies, enemies grabbing and throwing, Muddle Bud
  fights. They have only what every enemy has: place, life, brain verb, form, hits.
