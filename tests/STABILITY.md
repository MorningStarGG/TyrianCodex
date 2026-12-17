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

The UI tests exercise GW2UI resizing, stacking, profile binding, and pointer routing in a shared ImGui context. The offline wiki fixture uses the real sanitizer and litehtml renderer with the fallback and bundled fonts. It checks table contrast after CSS resolution, hover styles, links after scrolling, wide tables, and section positions during reflow. The vendor fixture checks cell positions at all 29 zoom levels and crosses CSS breakpoints in both directions, including a paused drag and a release without motion.

The wiki checks also inspect the ImGui draw list for white fills over text, verify late image sizing, and exercise sidebar links and wrapped hit areas. The navigation test runs the real wiki worker against simulated HTTP responses and an isolated cache. It covers simultaneous tabs, closing a tab during a load, section links, search failures, refresh retries, tab overflow, and shutdown.

## In-game release checks

Use a test character. Record the addon, Nexus, game and GPU driver versions, display layout, and UI scale. Repeat with Tyrian Codex as the only active addon first.

1. **Show on Map**. In Dredgehaunt Cliffs select Mountain's Tail Waypoint with **Map recenter probe** off and **Map assist debug overlay** on. Zoom in until the waypoint is offscreen, then close the map. Start with the map closed and leave the pointer over the button. Check that the target remains visible during settling. Ignored opening checks should leave the attempts and zero counts at zero. Verify that the map pans to the waypoint and the status reaches centered or close enough. Show two different objectives without closing it, then repeat in Fields of Ruin with Help the people of Ebonhawke. Repeat with the map already open, both guide styles, and the Map recenter probe on and off. The guide should be clickable again after each pan.
2. **Input ownership**. Open another window over the map, focus a text field, hold a mouse button, or open a popup. Verify that the addon waits or stops without dragging that window. Close the map, change focus, change characters or manually drag the open map during a pan. Verify that no later drag or waypoint click fires. Test a second monitor and mismatched game and Nexus DPI settings.
3. **Travel**. Use Show target, then separately accept Travel with a confirmed waypoint. With the click option enabled, only eligible Travel should open the game confirmation. Switch choices and verify the marker and distance follow the new waypoint. Cancel the game confirmation.
4. **Info Panel**. Change bar size, edge, offset, opacity and profile repeatedly across all five bars. Right-click a transparent gap within a bar and outside it. Hide a bar with a menu open. Drag scrollbars and type in the guide, dashboard and settings after each group of edits. Assign, cancel and clear a shortcut. Test focus loss and hiding the UI during a drag.
5. **Disable and reload**. Exercise the tray, map, wiki images, and scrolling effects, then disable and re-enable through Nexus. Repeat with outstanding downloads and a hidden UI. Repeat after a resize and a font change. A paused renderer can defer cleanup until the next presented frame. Check normal game exit separately.

6. **Wiki**. Start at 75% global scale, open a long article with a table, then click the percentage. Check that the article, infobox and Contents use 100% while controls stay at 75%. Set 110%, enable **⇄**, then change global scale to 60% and 200%. Turn **⇄** off and confirm 110% returns. Test both fonts, narrow and wide windows, nested tables, rarity colors, links, tooltips, images, Contents jumps, scrolling on both axes, and switching tabs after zooming. Reopen the addon and check the saved zoom.
   - On **Mystic Clover**, check both recipe panels, all nine discipline names and levels, the 6 silver and 40 copper value, and the 23 collection links. These counts reflect the audited snapshot and can change with wiki edits. Check that **Show base ingredients** offers a readable external link prompt and that the item chat link pastes correctly in game.
   - Open **Spirit Shard** in a second tab. Switch tabs during a search and while opening a vendor section. Check Back, Forward and the restored section after a reload. Open enough tabs to trigger the paging arrows, then close the active tab and a background tab.
   - On **Spirit Shard**, open **Vendors** and compare 105%, 110%, 135%, 150% and 200%. Check that column headers, item names, icons and costs stay in their rows and the next vendor starts below the table. Scroll horizontally at high zoom and follow an item link.
   - Find **Recipe: Tlehco** and check that 5 and the Spirit Shard icon share the first line, with + 10,003 and the Karma icon on the next. Move the divider back and forth by a pixel several times. Check that the icons stay beside their amounts, hover over each icon and click it. Try a four-material price and a price with several coin denominations. Each added component should keep its plus sign and start a new line even in a wide window. Gold, silver and copper should share a line.
   - On **Mystic Clover** at 100%, check **Sold by**. The **BUY-4373** cost should show four lines with amounts 2, +2, +2 and +150. Resize the sidebar repeatedly and check that the Spirit Shard icon stays beside the third amount. Check the single Astral Acclaim cost at **Wizard's Vault** and the multi-currency rows under **Currency for**.
   - On **Spirit Shard**, check **BUY-4373** under **Vendors** and **Freezie’s Heart Statue** under **Used in**. Item names, rarity, discipline icons and notes should sit midway down tall rows. Narrow the window until an item link wraps. Hover and click both lines. Check that short costs and ingredient lists stay centered beside longer text.
   - Drag the window grip and the sidebar divider across narrow and wide sizes in both directions. Pause while holding, then release without moving. Text should rewrap as you drag and tables should remain intact when you release. Reopen the article directly at 135% and repeat after switching tabs.
7. **Dashboard**. Open the panel over the Nexus corner buttons from all four docks. Verify drawing and clicks agree, text focus stays put, and popups remain usable. Drag horizontally, vertically, then diagonally. Check the 80% cap, double-click to restore automatic height, lock the panel, and switch between profiles. Repeat at 60% with a long list and confirm the scrollbar and resize grip can both be used. Verify that the settings and wiki windows still resize at their original aspect ratio.
8. **Info Panel input**. Place an in-game window title bar under a bar at 0% opacity. Try dragging it, scrolling and right-clicking under a gap and under data in each mode. In **Click through gaps**, confirm text, ETA, distance and icons retain their tooltips and right-click menus. In **Full click-through**, check that all mouse input passes through. Test Alt, Ctrl, Shift and Disabled, releasing the modifier during a drag. Check Alt over a temporarily interactive bar on the map does not set a personal target. Verify settings across profiles, character changes and reloads.

If a problem recurs, record the exact steps and time, capture the relevant **Map assist debug overlay** or **Input probe** readout, and keep the full Nexus log and any crash log or dump. Remove private information before sharing. Check whether the log reached the post-render callback and app deletion. A completed unload alone cannot identify a crash cause.

The host test joins its own callback threads before unloading the library. It cannot exercise a host dispatching a previously copied callback after the DLL has been unmapped. That requires synchronization by the host.
