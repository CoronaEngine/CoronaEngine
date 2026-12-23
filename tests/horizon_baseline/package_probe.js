// Loaded only in the staged test copy. The Player shares the WolfDemo HUD's request pump.
(async function () {
    const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
    function check(value, message) {
        if (!value) throw new Error(message);
    }

    let bridge;
    let scene;
    async function signal(name, payload = {}) {
        const id = bridge["editor.signal"](name, JSON.stringify(payload));
        check(id > 0, "No signal " + name);
        for (;;) {
            await delay(50);
            for (const row of bridge["editor.results"]() || []) {
                if (row.id !== id) continue;
                check(row.ok, name + " " + row.json);
                return JSON.parse(row.json);
            }
        }
    }

    try {
        while (!window.coronaNative?.["editor.signal"]) await delay(100);
        bridge = window.coronaNative;
        while (!bridge["engine.info"]().initialized) await delay(100);
        if (role === "player") {
            const info = await request("game.info");
            check(info.modules > 0 && info.player && !info.error, "Game failed " + JSON.stringify(info));
            scene = info.scene;
            await request("game.menu", {open: true});
            check((await request("game.save")).saved, "save failed");
            check((await request("game.load")).loaded, "load failed");
            await request("game.menu", {open: false});
        } else {
            const initial = await signal("project.open", {path: project});
            check(initial.name === "WolfDemo" && initial.scene, "editor open");
            const document = {
                format: "corona.ui/1",
                resolution: {width: 1280, height: 720},
                screens: [{id: "hud", name: "Rollback", visibleWhen: "always", widgets: []}]
            };
            check((await signal("ui.load")).unmanaged, "Expected the original HUD");
            const conflict = await signal("ui.save", {document});
            check(!conflict.saved && conflict.reason === "unmanaged_page", "Missing overwrite guard");
            check((await signal("ui.save", {document, overwrite_page: true})).saved, "UI save failed");
            await signal("project.save");
            await signal("project.close");
            const reopened = await signal("project.open", {path: project});
            check(initial.name === reopened.name && reopened.scene, "editor reopen");
            const ui = await signal("ui.load");
            check(ui.exists && !ui.page_stale && ui.document.screens[0].name === "Rollback", "UI reload");
            scene = reopened.scene;
        }

        await delay(2500);
        // First-time renderer preparation may take longer than an SDK capture ticket.
        for (let attempt = 1; attempt <= 6; ++attempt) {
            const id = bridge["scene.request_screenshot"](scene, {
                path: "p7.png", timings_path: "p7-timings.csv", warmup_frames: 3, render_frames: 2
            });
            let state;
            do {
                await delay(250);
                state = bridge["scene.screenshot_state"](scene, id);
            } while (!state.done);
            if (state.ok) break;
            check(attempt < 6 && state.status === "Internal", JSON.stringify(state));
            console.error("P7 capture retry " + attempt + " " + JSON.stringify(state));
            await delay(2500);
        }
        await delay(1000);
        if (role === "player") await request("game.quit");
        else {
            await signal("project.close");
            bridge["engine.exit"]();
        }
    } catch (err) {
        console.error("P7 failed " + String(err) + " / " + err.stack);
        await delay(1500);
        if (bridge) bridge["engine.exit"]();
    }
})();
