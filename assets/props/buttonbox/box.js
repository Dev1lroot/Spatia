// The button box's own script: run by the host, beside its entities (Forma's func_button and func_door).
// The button triggers "flag" (both its pole and its pennant); here we hear it, and count.
var raised = 0;
on("start", function () { log("button box ready"); });
find("flag").forEach(function (f, i) {
    if (i == 0) f.on("trigger", function () { raised++; log("the flag goes " + (raised % 2 ? "up" : "down") + " (" + raised + ")"); });
});
