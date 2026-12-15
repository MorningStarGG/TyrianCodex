# Runtime stability checks

## Isolated Windows build

Run from the repository root in PowerShell. The empty addons directory disables deployment.

```powershell
cmake -S . -B build/stability -A x64 -DTC_BUILD_TESTS=ON "-DGW2_ADDONS_DIR:PATH="
cmake --build build/stability --config Release
ctest --test-dir build/stability -C Release --output-on-failure
python -B -m unittest discover -s tests
python -B validate_bundle.py data --manifest --current-content
& .\build\stability\Release\tc_host_test.exe (Resolve-Path build/stability/Release/TyrianCodex.dll).Path 100
```

The host test loads the built DLL in a stand-in for Nexus with an isolated settings directory and the D3D11 software renderer. It interrupts startup, runs normal and hidden frames, uses a transparent Info Panel bar, dispatches tray callbacks during disable, and checks all registrations before freeing each DLL. The map tests simulate a stationary map ignoring its first three drags at 30, 60 and 144 FPS. They also check zoom, stale game updates, manual takeover, and loss of movement after panning begins. These tests never move the system cursor.

## In-game release checks

Use a test character. Record the addon, Nexus, game and GPU driver versions, display layout, and UI scale. Repeat with Tyrian Codex as the only active addon first.

1. **Show on Map**. In Dredgehaunt Cliffs select Mountain's Tail Waypoint with **Map recenter probe** off and **Map assist debug overlay** on. Zoom in until the waypoint is offscreen, then close the map. Start with the map closed and leave the pointer over the button. Check that the target remains visible during settling. Ignored opening checks should leave the attempts and zero counts at zero. Verify that the map pans to the waypoint and the status reaches centered or close enough. Show two different objectives without closing it, then repeat in Fields of Ruin with Help the people of Ebonhawke. Repeat with the map already open, both guide styles, and the Map recenter probe on and off. The guide should be clickable again after each pan.
2. **Input ownership**. Open another window over the map, focus a text field, hold a mouse button, or open a popup. Verify that the addon waits or stops without dragging that window. Close the map, change focus, change characters or manually drag the open map during a pan. Verify that no later drag or waypoint click fires. Test a second monitor and mismatched game and Nexus DPI settings.
3. **Travel**. Use Show target, then separately accept Travel with a confirmed waypoint. With the click option enabled, only eligible Travel should open the game confirmation. Switch choices and verify the marker and distance follow the new waypoint. Cancel the game confirmation.
4. **Info Panel**. Change bar size, edge, offset, opacity and profile repeatedly across all five bars. Right-click a transparent gap within a bar and outside it. Hide a bar with a menu open. Drag scrollbars and type in the guide, dashboard and settings after each group of edits. Assign, cancel and clear a shortcut. Test focus loss and hiding the UI during a drag.
5. **Disable and reload**. Exercise the tray, map, wiki images, and scrolling effects, then disable and re-enable through Nexus. Repeat with outstanding downloads and a hidden UI. Repeat after a resize and a font change. A paused renderer can defer cleanup until the next presented frame. Check normal game exit separately.

If a problem recurs, record the exact steps and time, capture the relevant **Map assist debug overlay** or **Input probe** readout, and keep the full Nexus log and any crash log or dump. Remove private information before sharing. Check whether the log reached the post-render callback and app deletion. A completed unload alone cannot identify a crash cause.

The host test joins its own callback threads before unloading the library. It cannot exercise a host dispatching a previously copied callback after the DLL has been unmapped. That requires synchronization by the host.
