// The test world's own script: it hears the button and the door, and talks about it.
var opened = 0;
on("start", function () {
    log("Test world: " + find("door").length + " door, " + find("lift").length + " lift. Press the red button by the doorway.");
});
find("door").forEach(function (door) {
    door.on("trigger", function () {
        opened++;
        log("the door opens (" + opened + (opened === 1 ? " time)" : " times)"));
    });
});
// the lift (a func_actor: its own script runs it up and down) has been going a while
every(20, function () { log("the lift has been going for " + Math.round(game.time) + " s"); });
