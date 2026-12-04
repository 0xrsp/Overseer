---
name: ade-browser-testing
description: Verify a web UI you built or changed in the shared browser panel with the browser_* tools - start the dev server, open the page, act through accessibility refs, check console errors, screenshots and responsive layouts. Use after front-end changes, before saying a web feature works.
---

# Browser testing in multi-acc-ade

The browser panel is shared with the user: they see every page you open. Only use it when browser_* tools are in your
tool list; otherwise say that you could not check the page in a browser.

## 1. Start the app

- Start the dev server with `shell` and `run_in_background: true` (e.g. `npm run dev`, `python -m http.server 8000`).
  Never run it in the foreground: the call would block until the timeout.
- Read its output with `shell_output` (`wait: 3000`) to learn the URL / port and to catch startup errors.
- If the port isn't known, wait for it: `for i in $(seq 30); do curl -s -o /dev/null http://localhost:5173 && break; sleep 1; done`.
- Reuse a server that is already running instead of starting a second one on another port.

## 2. Look at the page

1. `browser_navigate` to the URL (localhost works).
2. `browser_snapshot` returns the accessibility tree as text with element refs. Read it instead of guessing selectors;
   it is cheaper and more reliable than a screenshot.
3. Act by ref: `browser_click`, `browser_type`, `browser_press`, `browser_select`, `browser_hover`. Take a new snapshot
   after anything that changes the page: refs from an old snapshot may be stale.
4. Use `browser_wait` (text, selector or network idle) after navigation or async actions rather than sleeping.

## 3. Check for problems

- `browser_console` after loading and after each important interaction: report errors and warnings you caused.
- `browser_network` for failed requests (4xx / 5xx, CORS, missing assets).
- `browser_screenshot` for visual checks (layout, overlap, colors, images). Look at it before claiming it looks right.
- Responsive: `browser_resize` to about 375x812 (phone), 768x1024 (tablet) and 1440x900 (desktop), then snapshot or
  screenshot each.
- `browser_eval` runs JavaScript in the page; it may need the user's approval, so prefer the other tools.

## 4. Finish

- Fix what you found, reload (`browser_reload`), and check again.
- Tell the user what you verified (pages, viewports, flows) and what you could not check.
- Leave the dev server running if the user is likely to keep working with it; otherwise stop it with `shell_kill`.
- The user may navigate the shared browser themselves; if the page is not what you expect, take a snapshot first.
