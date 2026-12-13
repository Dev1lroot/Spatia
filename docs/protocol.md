# The wire

TCP. Each message is a frame: a u32 length (the type and body), a u8 type, then the body, all little-endian. The
types and their bodies are in `src/common/net.hpp` (`Msg`). A frame is 1 MB at most; models go in 256 KB chunks.

## Joining

```
C -> S  Hello      version, name, public key (the character's Ed25519 key: its signature)
S -> C  Challenge  32-byte nonce, the host's id (fresh each start), whether it needs a password
C -> S  Auth       signature over ("Spatia join v1", host id, nonce, name, key);
                   password proof SHA-256("Spatia password v1" | nonce | password), or zeros
S -> C  Welcome    your id, the host's name, its Policy, the level's hash ("" the flat world) and size
        or Refused why
```

A player's uuid is derived from their key (`uuidFromKey`), never taken on its word. Clients check every PeerJoin's
uuid against its key. The password is never sent, only proved, and a proof is good for one nonce only. The host
refuses: another protocol version, a bad signature, a wrong password, a banned uuid, a full host. If the same uuid
joins again, the older connection is dropped.

## Models

Models are named by the SHA-256 of their bytes, and kept by each player in `~/.cache/spatia/assets/<hash>.forma`.

- **Offer.** A player offers a model with `AvatarOffer` or `PropPlace` (its hash and size). The host turns it down
  at once if the size is over its limit.
- **Upload.** If the host doesn't have the model, it sends `AssetWanted` and the player sends it in `AssetChunk`s.
  The host takes only what it asked for, in order, no bigger than said. It checks the hash, then reads the model
  and counts it itself (`formaStats`: triangles, size, shaders). Only then does the model come in (`AvatarSet`,
  `PropSpawn`) or get turned down (`AvatarRejected`, `PropRejected`, each with a reason).
- **Download.** Players fetch what they lack with `AssetRequest`. The host serves only models in use: the level,
  avatars, props.

## Being there

- `Pose` (feet, yaw, head and hands) about 30 times a second. The host passes it on as `PeerPose`.
- `Voice`: Opus packets of 20 ms, passed on as `PeerVoice`.
- `Chat`, passed on as `PeerChat`.
- `PropMove`: a prop carried in a hand, or let go. Only one player holds a prop at a time.
- `Block` (uuid, on): from then on the host never tells either player about the other. That covers PeerJoin,
  poses, voice, chat and props, and gets PeerLeave and PropGone instead. Clients send their block list on joining.

## Avatars' menus and screens

- `AvatarParams`: a player's avatar toggles and sliders, passed on as `PeerParams` to those who see them.
- Screens for everyone:
  - a player asks with `ScreenPlace`;
  - the host keeps the screen and tells everyone (`ScreenSpawn`, `ScreenMoved`, `ScreenGone`);
  - only its owner, or the admin, may move, size, pin, lock or remove it;
  - anyone may take a browser screen to another address, unless it is locked. An update that the host refuses
    gets a `ScreenMoved` back to its sender, carrying the screen as it is.

  A screen is its kind, its transform, its size, its URL (a browser's must be `http(s)`), then a flags byte:
  1 pinned (not moved by accident), 2 locked (only its owner uses it). Protocol 8 added the flags. A screen that only
  its owner sees never reaches the host.
- Poses also carry 15 viseme weights (lipsync) and each hand's finger curl (trigger, grip). Where a hand's fingers are
  tracked (OpenXR's XR_EXT_hand_tracking), its flag (POSE_FINGERS_L 16, POSE_FINGERS_R 32) is set and 20 bytes follow
  for it: thumb .. little, each three joints' bends (0 .. 255) and its spread (128 none). Protocol 7 added them.
- A pose ends with its **posture** (u8): 0 standing, 1 .. 6 the built-in poses (crouch, sit in the air, sit on the
  floor, lie face up, lie face down, crawl), 64 + k the avatar's own k-th (avatar.json "poses"). Protocol 9 added it.
- **Body trackers** (Spatia OSC, docs/osc.md): with the flag POSE_BODY (64), the pose ends with the hips' height (u8,
  of their height standing x 200; 255: as the game holds them), a count (u8, at most 64), then each tracked bone: its
  number in the avatar's model (u16) and its turn from the T-pose in the body's frame (four i16: x y z w, x 32767).
  A turn that isn't one (near zero) is left out. Protocol 10 added it.

## Avatars' heights

`AvatarHeight` (C->S, f32 cm; 0: as made) asks for a height. The host keeps it within the policy's shortest and
tallest (`avatarHeightCm`), from the model's own height as made. It tells everyone, the player too, the height each
avatar is shown at with `PeerHeight` (u32 id, f32 cm). It tells them again when the avatar or the limits change,
and to each player who joins. Protocol 5 added these and the limits to the policy.

## Pens

A pen is a prop whose prop.json says `"pen": true` (the policy's `pens` and `props` both on). The one who holds it
(`PropMove`) draws and rubs out with it; the host keeps the lines while the pen is there:

- `StrokeDraw` (C->S: u32 pen, u32 the player's own number for the line, u32 rgba, f32 width in metres, u16 n, n
  points): points added to that line (a new number: a new line). Points more than 3 m from the pen are dropped; a
  line holds 4096 points at most, a pen's lines 15000, the host's 60000.
- `StrokeGrow` (S->C: u32 line id, u32 pen, u32 author, u32 their number, u32 rgba, f32 width, u32 the first point's
  index, u16 n, n points), to those who see the pen's owner and the author; on joining, each pen's lines.
- `StrokeErase` (C->S: u32 pen, u8 all, u16 n, n line ids): the lines its back touched (each within 0.5 m of the
  pen), or all drawn with it (the admin's: every line).
- `StrokeGone` (S->C: u16 n, n line ids). A pen taken away takes its lines.

Protocol 11 added these, and `mirrors`, `browsers` and `pens` at the end of the policy: off, the host turns new ones
down and takes those up away (a player's own mirrors and browsers, which never reach the host, its client takes down).

Protocol 12 added `editor` after them (off unless the host switches it on): whether players may use the editor
(Place > Editor). What the editor makes is a prop like any other, put up with `PropPlace` and checked as one; the old
shapes are taken away with `PropRemove`. Switched off, what it made stays.

Protocol 13 made the limits each player's. The host keeps, by signature, what each may do (the defaults for whoever
joins; the admin anything), and sends each player the policy with their own in it (`Welcome`, and `PolicyUpdate`
when the world's or theirs changes): `props`, `maxPropTriangles`, `maxPropSize`, `maxPropsPerPlayer`, `mirrors`,
`browsers`, `pens` and `editor` are theirs, and two more come after `editor`: `physWand` (u8) and `interact` (u8).
Interact off, the host turns down all they would do (place, move, take away, press, draw, put up or change a
screen); a move turned down is answered with the prop's (or screen's) `PropMoved` (`ScreenMoved`), so their copy
goes back.

- `PropPhysics` (C->S: u32 prop, f32 mass, u8 flags: 1 gravity, 2 collision): the phys wand. The host takes it only
  from one who may use the wand (and interact), holding a wand prop, of a prop they could move (one that says
  `grab`, their own, or any for the admin); the mass is kept between 0.01 and 10000 kg. S->C the same, to all who
  see its owner, when it changes and after each `PropSpawn`. A prop that collides lands on the others that do (on
  their boxes, as turned), and players walk against it. A prop.json may say `"physics": {"collision": true}`, and
  `"wand": true` makes a prop a phys wand.

Protocol 14 gave the host a physics world (server/physics, on Jolt Physics): props with gravity are simulated
there, and those held move by their holder's `PropMove` (pushing what they meet). `PropPhysics` gained f32 friction
and f32 bounce after its flags, both ways.

- `PropStates` (S->C: u16 n, n x (u32 prop, transform, V3 velocity, V3 spin)): the props that moved on their own
  since the last, to each who sees their owner, at most 30 times a second and 1000 to a message. One that came to
  rest is sent once more, its velocity and spin 0. A player draws each a little ahead by its speed and spin
  (at most a tenth of a second), smoothing towards it.
- The host takes a player's `Pose` as their body in the physics (a capsule from their feet to the top of their head,
  and in VR their tracked hands): it pushes props with gravity and is never pushed.

## The world changed

The admin may move everyone to another world while they are there (World > Change the world). The host reads the new
level first (if it can't, nothing changes), then tells everyone `LevelChange` (S->C: str level hash, "" the flat
world; u64 its size) and where its entities are (`WorldPoses`). Players fetch the level by its hash, as on joining,
and stand at its spawn. Props stay, and fall onto the new floors. Protocol 6 added it.

## Worlds and props that move

The host runs the scripts: the world's (a `.world`'s, or a `.forma` level's entities) and each `.prop`'s. Players
only say what they did and are told where things are.

- `WorldPoses` (S->C): the world's entities moved; each entity's pose is between two of its states, and how far.
  `WorldUse` (C->S) presses one; `WorldTouch` (C->S) says a player walked into one or out.
- `PropPoses` (S->C): the same for one prop's entities (its id first). `PropUse` (C->S) presses one of them. A
  player joining gets every prop's poses after its `PropSpawn`.
- **Props' physics.** A `.prop` whose `prop.json` gives it physics falls when it is let go, at the speed the hand
  moved it, less for a heavy one. It bounces, slides and stops. The host steps it, sends `PropMoved` about 20 times
  a second while it moves, and once more when it rests. Props with `"grab": false` are moved by their owner (or
  the admin) only.

Protocol 4 added `PropPoses`, `PropUse` and the policy's prop scripts switch; 3 had added the world's messages.

## The host's rules

`Policy` (`src/common/types.hpp`) covers:

- avatars: their own allowed or not, the largest file, the most triangles, the shortest and tallest (cm);
- props: allowed or not, the largest file, the most triangles, the largest size (W, H, L in metres, scale
  included), how many each player may place;
- whether models' own shaders, avatars' scripts and props' scripts run;
- whether players may put up screens for everyone, and how many each;
- the most players.

When the host changes it, everyone gets `PolicyUpdate`. Avatars over the new limits fall back to the default, and
props over them are taken away.
