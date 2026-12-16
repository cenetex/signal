(function () {
  var forced = /(?:^|[?&])touch=1(?:&|$)/.test(window.location.search);
  var coarse = window.matchMedia && window.matchMedia("(pointer: coarse)").matches;
  var hasTouch = navigator.maxTouchPoints && navigator.maxTouchPoints > 0;
  var hasGamepadApi = typeof navigator.getGamepads === "function";
  var installTouchUi = forced || coarse || hasTouch;
  if (!installTouchUi && !hasGamepadApi) return;

  var ACTION = {
    thrust: 1,
    brake: 2,
    left: 3,
    right: 4,
    fire: 5,
    tractor: 6,
    use: 7,
    hail: 8,
    boost: 9,
    plan: 10,
    cycle: 11,
    tab: 12,
    page: 13,
    sell: 14,
    cargo: 15,
    tractorUpgrade: 16,
    lineage: 17,
    lineageProof: 18,
    one: 20,
    two: 21,
    three: 22,
    four: 23,
    five: 24,
    auto: 30,
    back: 31,
    recoveryConfirm: 32,
    guide: 33
  };

  var RECOVERY_FLAG = {
    visible: 1 << 0,
    canConfirm: 1 << 1,
    canCancel: 1 << 2,
    confirming: 1 << 3,
    result: 1 << 4,
    success: 1 << 5
  };

  var FLAG = {
    docked: 1 << 0,
    inDockRange: 1 << 1,
    dockingApproach: 1 << 2,
    planActive: 1 << 3,
    planGhost: 1 << 4,
    towingScaffold: 1 << 5,
    targetModule: 1 << 6,
    targetDock: 1 << 7,
    inspectingTarget: 1 << 8,
    stationDock: 1 << 9,
    stationTrade: 1 << 10,
    stationWork: 1 << 11,
    stationYard: 1 << 12,
    hasCargo: 1 << 13,
    autopilotOn: 1 << 14,
    autopilotReady: 1 << 15,
    canFlight: 1 << 16,
    canMine: 1 << 17,
    canTractor: 1 << 18,
    canScan: 1 << 19,
    canUse: 1 << 20,
    canPlan: 1 << 21,
    canCycle: 1 << 22,
    canPage: 1 << 23,
    canSell: 1 << 24,
    canDigits: 1 << 25,
    canRepair: 1 << 26,
    canUpgradeMine: 1 << 27,
    canUpgradeHold: 1 << 28,
    canUpgradeTractor: 1 << 29,
    canLineage: 1 << 30,
    lineageOpen: 1 << 31
  };

  var fallbackKeys = {
    33: ["g", "KeyG", 71],
    1: ["w", "KeyW", 87],
    2: ["s", "KeyS", 83],
    3: ["a", "KeyA", 65],
    4: ["d", "KeyD", 68],
    5: ["m", "KeyM", 77],
    6: [" ", "Space", 32],
    7: ["e", "KeyE", 69],
    8: ["h", "KeyH", 72],
    9: ["Shift", "ShiftLeft", 16],
    10: ["b", "KeyB", 66],
    11: ["r", "KeyR", 82],
    12: ["Tab", "Tab", 9],
    13: ["f", "KeyF", 70],
    14: ["s", "KeyS", 83],
    15: ["c", "KeyC", 67],
    16: ["t", "KeyT", 84],
    17: ["l", "KeyL", 76],
    18: ["i", "KeyI", 73],
    20: ["1", "Digit1", 49],
    21: ["2", "Digit2", 50],
    22: ["3", "Digit3", 51],
    23: ["4", "Digit4", 52],
    24: ["5", "Digit5", 53],
    31: ["Escape", "Escape", 27],
    32: ["Enter", "Enter", 13]
  };

  var controls = {};
  var controlsRoot = null;
  var leftGroup = null;
  var rightGroup = null;
  var secondaryGroup = null;
  var stationGroup = null;
  var recoveryGroup = null;

  function gameModule() {
    return window.SignalGameModule || window.Module;
  }

  function wasmCall(name, returnType, argTypes, args) {
    var m = gameModule();
    try {
      if (m && typeof m["_" + name] === "function") {
        return m["_" + name].apply(m, args || []);
      }
      if (!window.SignalGameWasmReady) return null;
      if (m && typeof m.ccall === "function") {
        return m.ccall(name, returnType || null, argTypes || [], args || []);
      }
    } catch (_) {
      return null;
    }
    return null;
  }

  function canvas() {
    var m = gameModule();
    return (m && m.canvas) || document.getElementById("canvas");
  }

  function fallbackKey(action, down) {
    var def = fallbackKeys[action];
    if (!def) return;
    var target = canvas() || window;
    var ev = new KeyboardEvent(down ? "keydown" : "keyup", {
      key: def[0],
      code: def[1],
      keyCode: def[2],
      which: def[2],
      bubbles: true,
      cancelable: true
    });
    target.dispatchEvent(ev);
    window.dispatchEvent(ev);
  }

  function send(action, down) {
    if (down) wasmCall("signal_guide_touch_mode", null, ["number"], [1]);
    if (wasmCall("signal_mobile_key", null, ["number", "number"],
                 [action, down ? 1 : 0]) === null) {
      fallbackKey(action, down);
    }
  }

  function clearHeld() {
    Object.keys(controls).forEach(function (name) {
      var el = controls[name];
      if (el && el.signalTouchRelease) el.signalTouchRelease();
    });
    wasmCall("signal_mobile_clear", null, [], []);
  }

  function tap(action) {
    send(action, true);
    window.setTimeout(function () { send(action, false); }, 80);
  }

  function focusGame() {
    var c = canvas();
    if (c && c.focus) c.focus();
  }

  function has(flags, flag) {
    return (flags & flag) !== 0;
  }

  function fallbackFlags() {
    return FLAG.canFlight | FLAG.canMine | FLAG.canTractor |
      FLAG.canScan | FLAG.canUse | FLAG.canPlan | FLAG.autopilotReady;
  }

  function mobileFlags() {
    var flags = wasmCall("signal_mobile_control_flags", "number", [], []);
    return flags === null ? fallbackFlags() : (flags | 0);
  }

  function recoveryFlags() {
    var flags = wasmCall(
      "signal_legacy_recovery_ui_flags", "number", [], []);
    return flags === null ? 0 : (flags | 0);
  }

  function mobileDigitMask(flags) {
    if (!has(flags, FLAG.canDigits)) return 0;
    var mask = wasmCall("signal_mobile_digit_mask", "number", [], []);
    return mask === null ? 31 : (mask | 0);
  }

  var controlGlyphs = {
    boost: "M3 16l7-5 7 5M3 10l7-5 7 5",
    thrust: "M10 2l7 15-7-3-7 3z",
    brake: "M3 5l7 6 7-6M3 16h14",
    fire: "M3 17l8-8M7 3l9 2 2 9-6 3M4 11l4 4",
    tractor: "M3 6h5v8H3zM12 4l5 6-5 6M8 10h9",
    scan: "M6 3H3v4m11-4h3v4M3 13v4h3m11-4v4h-3M7 10h6M10 7v6",
    auto: "M10 2l8 8-8 8-8-8zM10 8v4",
    use: "M5 14l5-9 5 9M2 7V3h16v4M2 13v4h16v-4",
    tab: "M2 4h16v12H2zM7 4v12M7 9h11",
    guide: "M2 10h16M10 2v16M6 6l8 8M14 6l-8 8"
  };

  function button(label, action, mode, className, controlName) {
    var el = document.createElement("button");
    el.type = "button";
    el.className = "signal-touch-button" + (className ? " " + className : "");
    el.textContent = label;
    el.setAttribute("aria-label", label);
    if (controlGlyphs[controlName]) {
      var glyph = '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 20 20">' +
        '<path d="' + controlGlyphs[controlName] + '" fill="none" stroke="white" stroke-width="1.5"/></svg>';
      el.style.setProperty("--glyph", "url(data:image/svg+xml," + encodeURIComponent(glyph) + ")");
      el.classList.add("has-glyph");
    }
    el.dataset.action = String(action);
    el.dataset.mode = mode || "tap";
    el.dataset.control = controlName;
    controls[controlName] = el;
    return el;
  }

  function addButton(parent, name, label, action, mode, className) {
    var el = button(label, action, mode, className, name);
    parent.appendChild(el);
    return el;
  }

  function installStyles() {
    var style = document.createElement("style");
    style.textContent = `
      .signal-touch-controls {
        position:fixed; inset:0; z-index:12; pointer-events:none;
        -webkit-user-select:none; user-select:none;
        --edge:max(12px,env(safe-area-inset-bottom)); --side:max(12px,env(safe-area-inset-right));
        --left-side:max(12px,env(safe-area-inset-left)); --top-edge:max(12px,env(safe-area-inset-top));
      }
      .signal-touch-controls * { box-sizing:border-box; -webkit-tap-highlight-color:transparent }
      .signal-touch-button {
        display:flex; align-items:center; justify-content:center; gap:6px;
        min-width:48px; min-height:44px; padding:0 5px;
        border:1px solid var(--edge-line); border-radius:2px;
        background:var(--plate); color:var(--ink);
        font:700 11px/1.1 var(--display); text-transform:uppercase;
        pointer-events:auto; touch-action:none; overflow-wrap:anywhere;
        box-shadow:inset 0 1px #6ffff212; cursor:pointer;
      }
      .signal-touch-stack[hidden], .signal-touch-button:disabled { display:none!important }
      .signal-touch-button.has-glyph::before {
        content:""; display:block; width:16px; height:16px; flex:none;
        background:currentColor; mask:var(--glyph) center/contain no-repeat;
      }
      .signal-touch-right .has-glyph:not(.use) { flex-direction:column; gap:3px }
      .signal-touch-station .has-glyph { gap:3px }
      .signal-touch-station .has-glyph::before { width:13px; height:13px }
      .signal-touch-button:focus-visible { outline:2px solid var(--ink); outline-offset:1px }
      .signal-touch-controls .signal-touch-stack .signal-touch-button:is(:active,.is-held) {
        background:var(--signal); border-color:#dbfffb; color:var(--bg); box-shadow:0 0 10px #5bffdb45;
      }
      .signal-touch-controls .signal-touch-right :is(.use,.fire):is(:active,.is-held) {
        --signal:var(--ore);
      }
      .signal-touch-stack{position:absolute;display:grid;gap:7px;pointer-events:none}
      .signal-touch-left{left:var(--left-side);bottom:var(--edge);grid-template-columns:repeat(2,58px);grid-template-rows:46px 58px}
      .signal-touch-left .boost{grid-column:1/span 2;grid-row:1;color:var(--signal)}
      .signal-touch-left .left{grid-column:1;grid-row:2}.signal-touch-left .right{grid-column:2;grid-row:2}
      .signal-touch-left .left,.signal-touch-left .right{min-height:58px;color:var(--signal);font-size:18px}
      .signal-touch-right{right:var(--side);bottom:var(--edge);grid-template-columns:60px 72px;grid-template-rows:52px 58px 58px 40px}
      .signal-touch-right .use{grid-column:1/span 2;grid-row:1;min-height:52px;color:var(--ore);border-color:rgba(247,211,137,.44);font-size:11px}
      .signal-touch-right .fire{grid-column:1;grid-row:2}.signal-touch-right .thrust{grid-column:2;grid-row:2}.signal-touch-right .tractor{grid-column:1;grid-row:3}.signal-touch-right .brake{grid-column:2;grid-row:3}.signal-touch-right .scan{grid-column:1;grid-row:4}.signal-touch-right .auto{grid-column:2;grid-row:4}
      .signal-touch-right .thrust,.signal-touch-right .brake{min-height:58px;color:var(--ink)}
      .signal-touch-right .fire,.signal-touch-right .tractor{min-height:58px}
      .signal-touch-right .fire{color:var(--ore)}.signal-touch-right .tractor{color:var(--signal)}
      .signal-touch-right .scan,.signal-touch-right .auto{min-height:40px;font-size:10px}
      .signal-touch-secondary{right:var(--side);bottom:calc(var(--edge) + 232px);grid-template-columns:repeat(2,62px);grid-template-rows:38px}
      .signal-touch-secondary .plan{grid-column:1;grid-row:1}.signal-touch-secondary .cycle{grid-column:2;grid-row:1}
      .signal-touch-secondary .signal-touch-button{min-height:38px;font-size:9px}
      .signal-touch-station{left:50%;top:var(--top-edge);transform:translateX(-50%);width:min(540px,calc(100vw - 20px));display:flex;flex-wrap:wrap;gap:5px}
      .signal-touch-station .signal-touch-button{flex:1 0 44px;height:44px;min-width:0;padding:0 3px;font-size:11px}
      .signal-touch-station .wide{flex-basis:67px}
      .signal-touch-station .yard{flex-basis:81px;color:#b7e1df;font-size:10px}
      .signal-touch-station .yard[data-control^=hull] { flex-basis:57px; padding:0; font-size:10px }
      .is-yard .signal-touch-station [data-control=tab] { flex:0 0 57px; flex-direction:column; font-size:10px }
      .signal-touch-station :is([data-control=hull8],[data-control=hull9]) {
        color:var(--signal); border-color:#388c85;
      }
      .signal-touch-station [data-control=tab]{flex:0 0 92px;color:var(--signal)}
      .is-docked .signal-touch-right{grid-template-rows:48px 42px}.is-docked .signal-touch-right .scan,.is-docked .signal-touch-right .auto{grid-row:2}
      .is-docked .signal-touch-guide{bottom:var(--edge)}.is-recovery .signal-touch-guide{display:none}
      @media (max-height:519px) and (min-width:640px){.is-docked .signal-touch-station{left:var(--left-side);transform:none;width:138px}.is-docked .signal-touch-station .signal-touch-button{flex-basis:64px;min-height:32px;height:34px;font-size:9px}.is-docked .signal-touch-guide{left:auto;right:var(--side);bottom:calc(var(--edge) + 104px)}}
      .signal-touch-guide{left:var(--left-side);bottom:calc(var(--edge) + 130px);width:110px}.signal-touch-guide .guide{min-height:38px}
      .signal-touch-recovery{left:50%;bottom:var(--edge);transform:translateX(-50%);width:min(360px,calc(100vw - 24px));grid-template-columns:repeat(2,minmax(0,1fr));gap:10px}
      .signal-touch-recovery .signal-touch-button{min-width:0;min-height:52px;font-size:11px}
      .signal-touch-recovery .recovery-confirm{color:#dffff4;border-color:rgba(128,255,213,.72)}
      .signal-touch-recovery .recovery-cancel{color:var(--ore);border-color:rgba(247,211,137,.52)}
      @media (min-width:860px) and (pointer:fine){.signal-touch-controls{display:none}}
      @media (max-width:560px){.signal-touch-controls{--edge:max(12px,env(safe-area-inset-bottom));--side:max(10px,env(safe-area-inset-right));--left-side:max(10px,env(safe-area-inset-left));--top-edge:max(10px,env(safe-area-inset-top))}.signal-touch-button{min-width:44px;min-height:42px;font-size:10px}.signal-touch-left{grid-template-columns:repeat(2,54px);grid-template-rows:42px 54px;gap:6px}.signal-touch-left .left,.signal-touch-left .right{min-height:54px;font-size:17px}.signal-touch-right{grid-template-columns:56px 66px;grid-template-rows:48px 54px 54px 38px;gap:6px}.signal-touch-right .use{min-height:48px}.signal-touch-right .thrust,.signal-touch-right .brake,.signal-touch-right .fire,.signal-touch-right .tractor{min-height:54px}.signal-touch-secondary{bottom:calc(var(--edge) + 218px);grid-template-columns:repeat(2,58px);gap:6px}.signal-touch-station{width:calc(100vw - 20px);grid-auto-rows:34px}}
      @media (max-height:520px){.signal-touch-controls{--edge:max(8px,env(safe-area-inset-bottom));--side:max(8px,env(safe-area-inset-right));--left-side:max(8px,env(safe-area-inset-left));--top-edge:max(8px,env(safe-area-inset-top))}.signal-touch-left{grid-template-columns:repeat(2,52px);grid-template-rows:40px 50px}.signal-touch-right{grid-template-columns:52px 62px;grid-template-rows:44px 50px 50px 36px}.signal-touch-left .left,.signal-touch-left .right,.signal-touch-right .thrust,.signal-touch-right .brake,.signal-touch-right .fire,.signal-touch-right .tractor{min-height:50px}.signal-touch-secondary{bottom:calc(var(--edge) + 224px);grid-template-columns:repeat(2,54px)}.signal-touch-station{grid-auto-rows:32px}.signal-touch-station .signal-touch-button{min-height:32px}}
      @media (max-width:359px) {
        .signal-touch-left { grid-template-columns:repeat(2,48px) }
        .signal-touch-right { grid-template-columns:48px 54px }
        .signal-touch-guide { width:102px }
        .signal-touch-button { padding-inline:2px }
      }
    `;
    document.head.appendChild(style);
  }

  function bindButton(el) {
    var action = Number(el.dataset.action);
    var mode = el.dataset.mode;
    var pointerId = null;
    var held = false;
    var toggled = false;

    function releaseHeld() {
      if (held) send(action, false);
      held = false;
      toggled = false;
      pointerId = null;
      el.classList.remove("is-held");
    }

    el.signalTouchRelease = releaseHeld;

    el.addEventListener("pointerdown", function (ev) {
      ev.preventDefault();
      ev.stopPropagation();
      if (el.hidden || el.disabled) return;
      focusGame();
      pointerId = ev.pointerId;
      if (el.setPointerCapture) el.setPointerCapture(pointerId);
      if (mode === "hold") {
        held = true;
        el.classList.add("is-held");
        send(action, true);
      } else if (mode === "toggle") {
        toggled = !toggled;
        if (toggled) {
          held = true;
          el.classList.add("is-held");
          send(action, true);
        } else {
          releaseHeld();
        }
      } else {
        tap(action);
      }
    });

    function release(ev) {
      if (pointerId !== null && ev.pointerId !== pointerId) return;
      ev.preventDefault();
      ev.stopPropagation();
      if (mode === "hold") {
        releaseHeld();
      } else {
        pointerId = null;
      }
    }

    el.addEventListener("pointerup", release);
    el.addEventListener("pointercancel", release);
    el.addEventListener("lostpointercapture", function () {
      if (mode === "hold") {
        releaseHeld();
      } else {
        pointerId = null;
      }
    });
  }

  function setButton(name, enabled, label) {
    var el = controls[name];
    if (!el) return;
    if (label && el.textContent !== label) {
      el.textContent = label;
      el.setAttribute("aria-label", label);
    }
    if (!enabled && !el.disabled && el.signalTouchRelease) {
      el.signalTouchRelease();
    }
    el.disabled = !enabled;
    el.classList.toggle("is-disabled", !enabled);
    el.setAttribute("aria-disabled", enabled ? "false" : "true");
  }

  function reassertHeldControls() {
    Object.keys(controls).forEach(function (name) {
      var el = controls[name];
      if (!el || el.hidden || el.disabled || !el.classList.contains("is-held")) return;
      send(Number(el.dataset.action), true);
    });
  }

  function setGroupVisible(group, visible) {
    if (!group) return;
    if (!visible && !group.hidden) {
      Array.prototype.forEach.call(group.querySelectorAll(".signal-touch-button"), function (el) {
        if (el.signalTouchRelease) el.signalTouchRelease();
      });
    }
    group.hidden = !visible;
  }

  var yardHullCount = 10;
  var digits = ["one", "two", "three", "four", "five", "six", "seven", "eight", "nine"];

  function yardLabel(action) {
    var mod = gameModule();
    if (!mod || typeof mod.ccall !== "function") return "";
    return mod.ccall("signal_mobile_yard_label", "string", ["number"], [action]);
  }

  var shortHullLabels = {
    "Frame-1 Tractor Drone": "Tow drone",
    "Frame-1 Laser Drone": "Laser drone",
    "Frame-1 Cargo Drone": "Cargo drone",
    "Frame-2 Mining Workboat": "Workboat",
    "Heavy Freighter": "Heavy"
  };

  function setDigits(enabled, digitMask, yard) {
    digits.forEach(function (name, index) {
      var available = enabled && ((digitMask & (1 << index)) !== 0);
      controls[name].classList.toggle("yard", yard);
      var label = String(index + 1);
      if (yard && available) label += " " + yardLabel(20 + index);
      setButton(name, available, label);
    });
    for (var i = 0; i < yardHullCount; i++) {
      var hull = yard ? yardLabel(40 + i) : "";
      var name = "hull" + i;
      setButton(name, !!hull, shortHullLabels[hull] || hull);
      if (shortHullLabels[hull]) controls[name].setAttribute("aria-label", hull);
    }
  }

  function useLabel(flags) {
    if (has(flags, FLAG.docked)) return "Launch";
    if (has(flags, FLAG.planActive)) {
      return has(flags, FLAG.planGhost) ? "Lock" : "Place";
    }
    if (has(flags, FLAG.towingScaffold)) return "Place";
    if (has(flags, FLAG.targetDock)) return "Dock";
    if (has(flags, FLAG.targetModule)) {
      return has(flags, FLAG.inspectingTarget) ? "Close" : "Inspect";
    }
    if (has(flags, FLAG.inDockRange)) return "Dock";
    return "Use";
  }

  var guideTouchVisible = null;
  function refreshControls() {
    if (window.SignalGameWasmReady) {
      var visible = !!controlsRoot && window.getComputedStyle(controlsRoot).display !== "none";
      if (visible !== guideTouchVisible) {
        wasmCall("signal_guide_touch_mode", null, ["number"], [visible ? 1 : 0]);
        guideTouchVisible = visible;
      }
    }
    var recovery = recoveryFlags();
    var recoveryVisible = has(recovery, RECOVERY_FLAG.visible);
    if (controlsRoot) {
      controlsRoot.classList.toggle("is-recovery", recoveryVisible);
    }
    if (recoveryVisible) {
      setButton(
        "recoveryConfirm",
        has(recovery, RECOVERY_FLAG.canConfirm),
        has(recovery, RECOVERY_FLAG.confirming) ? "Verifying" : "Recover");
      setButton(
        "recoveryCancel",
        has(recovery, RECOVERY_FLAG.canCancel),
        has(recovery, RECOVERY_FLAG.result) ? "Closed" : "Leave Untouched");
      setGroupVisible(leftGroup, false);
      setGroupVisible(rightGroup, false);
      setGroupVisible(secondaryGroup, false);
      setGroupVisible(stationGroup, false);
      setGroupVisible(recoveryGroup, true);
      return;
    }

    setGroupVisible(recoveryGroup, false);
    setGroupVisible(leftGroup, true);
    setGroupVisible(rightGroup, true);
    setGroupVisible(secondaryGroup, true);

    var flags = mobileFlags();
    var flight = has(flags, FLAG.canFlight);
    var docked = has(flags, FLAG.docked);
    var planActive = has(flags, FLAG.planActive);
    var dockView = has(flags, FLAG.stationDock);
    var tradeView = has(flags, FLAG.stationTrade);
    var workView = has(flags, FLAG.stationWork);
    var yardView = has(flags, FLAG.stationYard);
    var lineageOpen = has(flags, FLAG.lineageOpen);

    if (controlsRoot) {
      controlsRoot.classList.toggle("is-docked", docked);
      controlsRoot.classList.toggle("is-flight", flight && !docked);
      controlsRoot.classList.toggle("is-plan", planActive);
      controlsRoot.classList.toggle("is-yard", yardView);
      controlsRoot.classList.toggle("is-station", docked || tradeView || workView || yardView);
    }

    var storyFocus = wasmCall("signal_guide_story_focus", "number", [], []);
    setButton("guide", flight || docked, storyFocus ? "Work guide" : "Story guide");
    setButton("left", flight, "<");
    setButton("right", flight, ">");
    setButton("boost", flight, "Boost");
    setButton("thrust", flight, "Accel");
    setButton("brake", flight, "Brake");

    var tractorActive = controls.tractor && controls.tractor.classList.contains("is-held");
    var tractorLabel = has(flags, FLAG.towingScaffold) ? "Release" :
      (tractorActive ? "Tow On" : "Tow");

    setButton("use", has(flags, FLAG.canUse), useLabel(flags));
    setButton("fire", has(flags, FLAG.canMine), "Mine");
    setButton("tractor", has(flags, FLAG.canTractor), tractorLabel);
    setButton("scan", has(flags, FLAG.canScan), "Scan");
    setButton("auto", has(flags, FLAG.autopilotReady), has(flags, FLAG.autopilotOn) ? "Auto Off" : "Auto");
    setButton("plan", has(flags, FLAG.canPlan), planActive ? "Exit" : "Plan");
    setButton("cycle", has(flags, FLAG.canCycle), "Type");

    setButton("tab", docked, "Panel");
    setButton("page", docked && has(flags, FLAG.canPage), lineageOpen ? "Proof Page" : "More");
    setButton("sell", docked && has(flags, FLAG.canSell), workView ? "Deliver" : "Sell");
    setButton("repair", docked && dockView && has(flags, FLAG.canRepair), "Repair");
    setButton("laser", docked && dockView && has(flags, FLAG.canUpgradeMine), "Laser+");
    setButton("cargo", docked && dockView && has(flags, FLAG.canUpgradeHold), "Hold+");
    setButton("tractorUpgrade", docked && dockView && has(flags, FLAG.canUpgradeTractor), "Tow+");
    setButton("lineage", docked && tradeView && has(flags, FLAG.canLineage),
      lineageOpen ? "Next Cargo" : "Lineage");
    setButton("lineageProof", docked && tradeView && lineageOpen, "Story / Proof");
    setButton("back", docked && tradeView && lineageOpen, "Market");

    setDigits(docked, mobileDigitMask(flags), yardView);

    reassertHeldControls();
    setGroupVisible(stationGroup, docked);
    var top = docked && visible ? Math.ceil(stationGroup.getBoundingClientRect().bottom) + 8 : 0;
    wasmCall("signal_mobile_station_top", null, ["number"], [top]);
  }

  var gamepadPrevConfirm = false;
  var gamepadPrevCancel = false;
  var gamepadRecoveryArmed = false;
  var gamepadRecoveryWasVisible = false;

  function firstConnectedGamepad() {
    if (!hasGamepadApi) return null;
    try {
      var pads = navigator.getGamepads() || [];
      for (var i = 0; i < pads.length; i++) {
        if (pads[i] && pads[i].connected !== false) return pads[i];
      }
    } catch (_) {}
    return null;
  }

  function pollRecoveryGamepad() {
    var recovery = recoveryFlags();
    var visible = has(recovery, RECOVERY_FLAG.visible);
    var pad = firstConnectedGamepad();
    var confirm = !!(pad && pad.buttons && pad.buttons[0] &&
      pad.buttons[0].pressed);
    var cancel = !!(pad && pad.buttons && pad.buttons[1] &&
      pad.buttons[1].pressed);

    if (!visible || !pad) {
      gamepadRecoveryArmed = false;
    } else {
      if (!gamepadRecoveryWasVisible) gamepadRecoveryArmed = false;
      if (!confirm && !cancel) gamepadRecoveryArmed = true;
      if (gamepadRecoveryArmed &&
          cancel && !gamepadPrevCancel &&
                 has(recovery, RECOVERY_FLAG.canCancel)) {
        tap(ACTION.back);
      } else if (gamepadRecoveryArmed &&
                 confirm && !gamepadPrevConfirm &&
                 has(recovery, RECOVERY_FLAG.canConfirm)) {
        tap(ACTION.recoveryConfirm);
      }
    }

    gamepadPrevConfirm = confirm;
    gamepadPrevCancel = cancel;
    gamepadRecoveryWasVisible = visible;
    window.requestAnimationFrame(pollRecoveryGamepad);
  }

  function installControls() {
    if (document.querySelector(".signal-touch-controls")) return;
    installStyles();

    var root = document.createElement("div");
    root.className = "signal-touch-controls";
    root.setAttribute("aria-hidden", "false");
    controlsRoot = root;

    var left = document.createElement("div");
    left.className = "signal-touch-stack signal-touch-left";
    leftGroup = left;
    addButton(left, "boost", "Boost", ACTION.boost, "hold", "boost");
    addButton(left, "left", "<", ACTION.left, "hold", "left");
    addButton(left, "right", ">", ACTION.right, "hold", "right");

    var right = document.createElement("div");
    right.className = "signal-touch-stack signal-touch-right";
    rightGroup = right;
    addButton(right, "use", "Use", ACTION.use, "tap", "use");
    addButton(right, "fire", "Mine", ACTION.fire, "hold", "fire");
    addButton(right, "thrust", "Accel", ACTION.thrust, "hold", "thrust");
    addButton(right, "tractor", "Tow", ACTION.tractor, "toggle", "tractor");
    addButton(right, "brake", "Brake", ACTION.brake, "hold", "brake");
    addButton(right, "scan", "Scan", ACTION.hail, "tap", "scan");
    addButton(right, "auto", "Auto", ACTION.auto, "tap", "auto");

    var secondary = document.createElement("div");
    secondary.className = "signal-touch-stack signal-touch-secondary";
    secondaryGroup = secondary;
    addButton(secondary, "plan", "Plan", ACTION.plan, "tap", "plan");
    addButton(secondary, "cycle", "Type", ACTION.cycle, "tap", "cycle");

    var station = document.createElement("div");
    station.className = "signal-touch-stack signal-touch-station";
    addButton(station, "tab", "Panel", ACTION.tab, "tap", "wide");
    addButton(station, "page", "More", ACTION.page, "tap", "wide");
    addButton(station, "sell", "Sell", ACTION.sell, "tap", "wide");
    addButton(station, "repair", "Repair", ACTION.cycle, "tap", "wide");
    addButton(station, "laser", "Laser+", ACTION.fire, "tap", "wide");
    addButton(station, "cargo", "Hold+", ACTION.cargo, "tap", "wide");
    addButton(station, "tractorUpgrade", "Tow+", ACTION.tractorUpgrade, "tap", "wide");
    digits.forEach(function (name, index) {
      addButton(station, name, String(index + 1), 20 + index, "tap", "");
    });
    for (var i = 0; i < yardHullCount; i++)
      addButton(station, "hull" + i, "", 40 + i, "tap", "yard");
    addButton(station, "lineage", "Lineage", ACTION.lineage, "tap", "lineage");
    addButton(station, "lineageProof", "Story / Proof", ACTION.lineageProof, "tap", "lineageProof");
    addButton(station, "back", "Market", ACTION.back, "tap", "back");

    var recovery = document.createElement("div");
    recovery.className = "signal-touch-stack signal-touch-recovery";
    addButton(
      recovery, "recoveryConfirm", "Recover",
      ACTION.recoveryConfirm, "tap", "recovery-confirm");
    addButton(
      recovery, "recoveryCancel", "Leave Untouched",
      ACTION.back, "tap", "recovery-cancel");

    var guide = document.createElement("div");
    guide.className = "signal-touch-stack signal-touch-guide";
    addButton(guide, "guide", "Story guide", ACTION.guide, "tap", "guide");
    root.appendChild(guide);
    root.appendChild(left);
    root.appendChild(right);
    root.appendChild(secondary);
    root.appendChild(station);
    root.appendChild(recovery);
    document.body.appendChild(root);

    stationGroup = station;
    recoveryGroup = recovery;
    Array.prototype.forEach.call(root.querySelectorAll(".signal-touch-button"), bindButton);
    refreshControls();
    window.setInterval(refreshControls, 120);
    window.requestAnimationFrame(pollRecoveryGamepad);

    document.addEventListener("visibilitychange", function () {
      if (document.hidden) clearHeld();
    });
    window.addEventListener("blur", clearHeld);
  }

  if (!installTouchUi) {
    window.requestAnimationFrame(pollRecoveryGamepad);
  } else if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", installControls);
  } else {
    installControls();
  }
})();
