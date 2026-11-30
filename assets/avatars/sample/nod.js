// The sample avatar's head nods while it talks, harder the louder.
// (An avatar script: avatar.json "scripts". See docs/avatars.md for what `avatar` has.)
function update() {
  avatar.turn("head", 1, 0, 0, Math.sin(avatar.time * 8) * avatar.speaking * 12);
}
