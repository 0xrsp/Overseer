---
name: ade-browser-testing
description: Verify a web UI you built or changed in the shared browser panel with the ade MCP browser tools (mcp__ade__browser / query / act) - start the dev server, open the page, act through accessibility refs, check console errors, failed requests, screenshots and responsive layouts. Use after front-end changes, before saying a web feature works.
---

# Browser testing in Overseer

The browser commands live on the app's MCP server `ade`, called as `{"tool": "<command>", "args": {...}}`:
- `browser` (`mcp__ade__browser`): navigation and interaction (`browser_tabs`, `browser_navigate`, `browser_back`, `browser_forward`, `browser_reload`, `browser_click`, `browser_type`, `browser_press`, `browser_hover`, `browser_select`, `browser_drag`, `browser_resize`, plus the read-only commands below).
- `query` (`mcp__ade__query`): read-only inspection (`browser_snapshot`, `browser_screenshot`, `browser_console`, `browser_network`, `browser_wait`).
- `act` (`mcp__ade__act`): `browser_eval` (JavaScript). Check exact schemas with `help` (`{"tools": ["browser_navigate"]}`).

The browser panel is shared with the user: they see every page you open. If no `ade` browser commands are available, say that you could not check the page in a browser.

## 1. Start the app

- Start the dev server in the background (`shell` with `run_in_background: true`, or your background command tool — e.g. `npm run dev`, `python -m http.server 8000`). Never run it in the foreground: the call would block until the timeout.
- Read its startup output (`shell_output` with `wait: 3000`, or the background task log) to learn the URL / port and catch startup errors.
- If the port isn't known yet, wait for it: `for i in $(seq 30); do curl -s -o /dev/null http://localhost:5173 && break; sleep 1; done`.
- Reuse a server that is already running instead of starting a second one on another port.

## 2. Look at the page

1. `browser_navigate {url}` opens the page in your own tab (created on first use, shown in the panel) and waits for
   it to load. `localhost:5173`, `http://127.0.0.1:8000/x` and file paths work. A refused connection comes back as an
   error ("is the server running on that port?").
2. `browser_snapshot` returns the page as an accessibility tree with element refs:
   `- textbox "Email" [required] [ref=e15]`. Read it instead of guessing selectors; it is cheaper and more reliable
   than a screenshot. Iframe contents are not included. Long pages are cut: pass `max_chars` for more.
3. Act by ref:
   - `browser_click {ref}` (`double`, `button: right`), `browser_hover {ref}`
   - `browser_type {ref, text}` replaces the field's value (`clear: false` appends, `submit: true` presses Enter)
     and returns the new value.
   - `browser_select {ref, values: ["Pro"]}` for native `<select>` (value or label). Custom dropdowns: click.
   - `browser_press {key}`: `Enter`, `Tab`, `Shift+Tab`, `Escape`, `ArrowDown`, `Ctrl+A`, ... (`ref` focuses first).
   - `browser_drag {from_ref, to_ref}`: mouse-event drags (sliders, sortable lists); not native HTML5 drag and drop.
4. Refs belong to one version of the page. After a navigation or a re-render, take a new snapshot; a stale ref
   gives an error saying so. Results tell you when an action navigated ("The page navigated to ...").
5. After async actions use `browser_wait` instead of sleeping: `{text: "Saved"}`, `{gone_text: "Loading"}`,
   `{selector: ".toast"}`, `{network_idle: true}`; `ms` is the time limit (default 10 s, max 30 s).

## 3. Check for problems

- `browser_console` after loading and after each important interaction. By default it shows only what was logged
  since your previous call (`since_last: false` for everything buffered; `level: "error"` to filter). Action
  results also mention new console errors: then read the console.
- `browser_network {failed_only: true}` for failed requests (4xx / 5xx, `net::ERR_...`, CORS, missing assets).
- `browser_screenshot` for visual checks (layout, overlap, colors, images); `ref` for one element, `full_page` for
  the whole page. Look at it before claiming it looks right.
- Responsive: `browser_resize {width: 375, height: 812, mobile: true}` (phone), `768x1024` (tablet), `1440x900`
  (desktop), then snapshot or screenshot each. `width: 0, height: 0` restores the panel size.
- `browser_eval {expression}` runs JavaScript and returns JSON (`document.title`, `(() => {...})()`; with `ref`,
  a function of the element: `el => el.value`). It may need the user's approval: prefer the other tools.
- JavaScript dialogs (`alert`, `confirm`) are accepted automatically and reported in the result.

## 4. Finish

- Fix what you found, `browser_reload`, and check again.
- Tell the user what you verified (pages, viewports, flows) and what you could not check.
- Leave the dev server running if the user is likely to keep working with it; otherwise stop it with `shell_kill`.
- The user may use the browser too. If a result says the user navigated your tab, take a new snapshot. Your other
  tabs: `browser_tabs {action: "list" | "new" | "select" | "close"}` (you can only close tabs you opened).
