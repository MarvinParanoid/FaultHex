/*
 * The interactive simulation on the FaultHex page.
 *
 * Nothing here runs FaultHex. A small model plays the scenario steps, and the
 * JSON, the message list, the numbers and the verdicts all come from that one
 * model. Money is integer cents in BigInt; no floating point is involved.
 */
(function () {
  "use strict";

  /* ---------- Model ---------- */

  var ORDER_QTY = 100n;

  function cents(px) {
    var parts = px.split(".");
    return BigInt(parts[0]) * 100n + BigInt(parts[1]);
  }

  function money(c) {
    return (c / 100n) + "." + String(c % 100n).padStart(2, "0");
  }

  /* Notional / quantity at six decimals, rounded half up. */
  function average(notional, qty) {
    if (qty === 0n) return "0.000000";
    var scaled = (notional * 10000n * 2n + qty) / (2n * qty);
    return (scaled / 1000000n) + "." + String(scaled % 1000000n).padStart(6, "0");
  }

  function newBook() {
    return { qty: 0n, notional: 0n, executions: 0 };
  }

  function book(state, qty, px) {
    state.qty += qty;
    state.notional += qty * cents(px);
    state.executions += 1;
  }

  function view(state) {
    return {
      qty: Number(state.qty),
      avgPx: average(state.notional, state.qty),
      executions: state.executions,
      notional: money(state.notional)
    };
  }

  /* `fault` is what the broker does; `careful` is how the application is written. */
  var CASES = {
    fill: {
      name: "duplicate-partial-fill",
      steps: function (o) {
        var s = [
          { ack: {} },
          { trade: { qty: "40", px: "100.00" } },
          { trade: { qty: "rest", px: "101.00" } }
        ];
        if (o.fault) {
          s[1].label = "fill1";
          s.splice(2, 0, { repeat_report: { step: "fill1" } });
        }
        return s;
      },
      run: runFill
    },
    cancel: {
      name: "cancel-reject",
      steps: function (o) {
        var s = [
          { ack: {} },
          { expect: { request: "cancel", within_ms: 5000 } },
          { reject_cancel: { reason: "broker_option" } },
          { expect: { request: "cancel", within_ms: 5000 } },
          { accept_cancel: {} }
        ];
        if (o.fault) s.splice(2, 0, { pending_cancel: {} });
        return s;
      },
      run: runCancel
    }
  };

  function scenario(id, o) {
    return {
      schema: "faulthex.scenario/1",
      name: CASES[id].name,
      orders: [{ id: "o1", match: { side: "buy", qty: String(ORDER_QTY) }, steps: CASES[id].steps(o) }],
      unmatched_orders: "end_run",
      end: { after_last_step_ms: 0, logout: "await_initiator" }
    };
  }

  function runFill(o) {
    var broker = newBook(), app = newBook();
    var seen = {}, reports = {}, frames = [], seq = 1, exec = 0;

    CASES.fill.steps(o).forEach(function (step, index) {
      var report, repeated = false, note;
      if (step.ack) {
        report = { exec: "E-" + (++exec), title: "New", qty: 0n };
      } else if (step.trade) {
        var qty = step.trade.qty === "rest" ? ORDER_QTY - broker.qty : BigInt(step.trade.qty);
        book(broker, qty, step.trade.px);
        report = { exec: "E-" + (++exec), title: "Fill " + qty + " @ " + step.trade.px, qty: qty, px: step.trade.px };
        if (step.label) reports[step.label] = report;
      } else {
        report = reports[step.repeat_report.step];
        repeated = true;
      }
      seq += 1;

      if (report.qty > 0n) {
        if (o.careful && seen[report.exec]) {
          note = "Already booked, skipped";
        } else {
          note = seen[report.exec] ? "Booked again" : "Booked";
          book(app, report.qty, report.px);
        }
        seen[report.exec] = true;
      } else {
        note = "Order accepted";
      }

      frames.push({
        step: index, dir: "in", hot: repeated, title: report.title,
        tag: repeated ? "Same ExecID" : "",
        fields: [["MsgSeqNum", String(seq)], ["ExecID", report.exec]],
        broker: view(broker), app: view(app),
        brokerNote: repeated ? "No new execution" : report.qty > 0n ? "Executed" : "Order accepted",
        appNote: note, wrong: app.qty !== broker.qty
      });
    });

    var last = frames[frames.length - 1];
    var same = ["qty", "avgPx", "executions", "notional"].every(function (k) { return last.broker[k] === last.app[k]; });
    return { frames: frames, faulthex: "PASS", test: same ? "PASS" : "FAIL" };
  }

  /* Broker: what FIX says (OrdStatus). Application: a simulated internal state; FaultHex never sees it. */
  function runCancel(o) {
    var b = { status: "New (working)", open: 100, next: "A" };
    var a = { status: "Working", open: 100, next: "A" };
    var frames = [], missed = null, steps = CASES.cancel.steps(o);

    function add(step, f) {
      f.step = step;
      f.broker = { status: b.status, open: b.open, next: b.next };
      f.app = { status: a.status, open: a.open, next: a.next };
      f.wrong = a.next !== b.next;
      frames.push(f);
    }

    steps.forEach(function (step, index) {
      if (missed) return;
      if (step.ack) {
        add(index, { dir: "in", title: "New", fields: [["ClOrdID", "A"]], brokerNote: "Order accepted", appNote: "Holds order A" });
      } else if (step.expect && index === 1) {
        add(index, { dir: "out", title: "Cancel request", fields: [["ClOrdID", "B"], ["OrigClOrdID", "A"]],
          brokerNote: "Request received", appNote: "Asks to cancel A" });
      } else if (step.pending_cancel) {
        b.status = "Pending Cancel";
        /* The mistake: a request that is only pending is taken for an accepted one. */
        if (!o.careful) a.next = "B";
        add(index, { dir: "in", hot: true, title: "Pending Cancel", tag: "Not accepted yet",
          fields: [["ClOrdID", "B"], ["OrigClOrdID", "A"]], brokerNote: "A remains working",
          appNote: o.careful ? "Still holds order A" : "Takes B for the order" });
      } else if (step.reject_cancel) {
        b.status = "New (working)";
        add(index, { dir: "in", title: "Cancel refused", fields: [["ClOrdID", "B"], ["OrigClOrdID", "A"]],
          brokerNote: "A remains working", appNote: a.next === "A" ? "Still holds order A" : "Still holds B, not A" });
      } else if (step.expect) {
        if (a.next === b.next) {
          add(index, { dir: "out", title: "Cancel request", fields: [["ClOrdID", "C"], ["OrigClOrdID", "A"]],
            brokerNote: "Request received", appNote: "Asks to cancel A" });
        } else {
          missed = { step: index, count: steps.length, within: step.expect.within_ms };
          add(index, { dir: "none", hot: true, title: "No request arrives", tag: "Window over",
            fields: [["Step " + (index + 1) + " of " + steps.length, "expect cancel"], ["Waited", step.expect.within_ms + " ms"]],
            brokerNote: "A remains working", appNote: "A cancel for B never leaves" });
        }
      } else {
        b = { status: "Canceled", open: 0, next: "none" };
        a = { status: "Canceled", open: 0, next: "none" };
        add(index, { dir: "in", title: "Canceled", fields: [["ClOrdID", "C"], ["OrigClOrdID", "A"]],
          brokerNote: "Order closed", appNote: "Order closed" });
      }
    });

    return { frames: frames, faulthex: missed ? "FAIL" : "PASS", test: missed ? "NOT NEEDED" : "PASS", missed: missed };
  }

  var MODEL = {
    run: function (id, o) { return CASES[id].run(o); },
    scenario: scenario,
    steps: function (id, o) { return CASES[id].steps(o); }
  };
  if (typeof module !== "undefined" && module.exports) { module.exports = MODEL; return; }

  /* ---------- Page ---------- */

  var root = document.getElementById("demo-app");
  if (!root) return;
  var $ = function (name) { return root.querySelector('[data-el="' + name + '"]'); };

  var TEXT = {
    fill: {
      fault: "Send the first fill twice",
      faultHint: "The same report, with the same ExecID",
      careful: "Check ExecID before booking",
      carefulHint: "Skip an execution it already has",
      expected: "The broker executes 40, then 60.",
      fix: "The repeat is the first report again: same ExecID (17), TransactTime (60) and body, under a new MsgSeqNum (34). " +
        "PossResend (97) is absent unless the scenario adds <code>\"poss_resend\": true</code>. It is not a session resend: " +
        "nobody asked for it with a ResendRequest, and PossDupFlag (43) is never set.",
      app: "Application"
    },
    cancel: {
      fault: "Report Pending Cancel first",
      faultHint: "Then refuse the cancel; order A remains working",
      careful: "Keep A until Canceled",
      carefulHint: "Pending Cancel is not taken for accepted",
      expected: "The broker refuses the first cancel. The scenario then expects a second one.",
      fix: "FIX does not oblige a client to ask again; this scenario does, with its second <code>expect</code> step. <code>within_ms</code> is how long FaultHex waits. " +
        "Without an <code>expect</code>, a cancel that never comes fails nothing. The refusal is an OrderCancelReject (35=9) with OrdStatus New: order A is still working. " +
        "There is no example project for this case; copy the file above.",
      app: "Application (simulated)"
    }
  };

  var DEFAULTS = { fault: true, careful: false };
  var config = { fill: { fault: true, careful: false }, cancel: { fault: true, careful: false } };
  var state = { id: "fill", shown: 0 };
  var result, timer = null;

  function opts() { return config[state.id]; }

  function esc(s) {
    return String(s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/"/g, "&quot;");
  }

  function inline(v) {
    if (typeof v === "string") return '<b>"' + esc(v) + '"</b>';
    if (typeof v !== "object") return "<b>" + v + "</b>";
    var keys = Object.keys(v);
    if (!keys.length) return "{}";
    return "{ " + keys.map(function (k) { return '<i>"' + k + '"</i>: ' + inline(v[k]); }).join(", ") + " }";
  }

  /* A labelled step takes two lines, as it would in a file. */
  function stepJson(s) {
    return "{ " + Object.keys(s).map(function (k) { return '<i>"' + k + '"</i>: ' + inline(s[k]); }).join(",\n    ") + " }";
  }

  function complete() { return state.shown === result.frames.length; }

  function renderJson() {
    var steps = MODEL.steps(state.id, opts()), now = complete() ? null : result.frames[state.shown - 1];
    $("json").innerHTML = '<span class="ln">[</span>' + steps.map(function (s, i) {
      var hot = s.repeat_report || s.pending_cancel;
      return '<span class="ln' + (hot ? " hot" : "") + (now && now.step === i ? " now" : "") + '">  ' +
        stepJson(s) + (i < steps.length - 1 ? "," : "") + "</span>";
    }).join("") + '<span class="ln">]</span>';
  }

  function blocks(qty, limit) {
    var out = "";
    for (var i = 0; i < 7; i++) out += '<i class="' + (i * 20 >= qty ? "" : i * 20 >= limit ? "over" : "on") + '"></i>';
    return '<span class="blocks" aria-hidden="true">' + out + "</span>";
  }

  function side(f, who) {
    var s = f[who], label = who === "broker" ? "Broker" : TEXT[state.id].app, main;
    if (state.id === "fill") {
      main = "<strong>" + s.qty + "</strong>" + blocks(s.qty, f.broker.qty);
    } else {
      main = '<strong class="word">' + (s.next === "none" ? "Closed" : "Order " + s.next) + "</strong>";
    }
    var bad = who === "app" && f.wrong;
    return '<div class="side ' + who + (bad ? " bad" : "") + '"><span class="who">' + label + "</span>" + main +
      "<small>" + esc(f[who + "Note"]) + "</small></div>";
  }

  var ARROW = { "in": ["→", "Broker to application"], out: ["←", "Application to broker"], none: ["×", "Nothing sent"] };

  /* Rows not reached yet keep their place but are hidden from assistive technology. */
  function renderLadder() {
    $("ladder").innerHTML = result.frames.map(function (f, i) {
      var later = i >= state.shown;
      var cls = "rung" + (f.hot ? " hot" : "") + (later ? " later" : "") + (i === state.shown - 1 && !complete() ? " now" : "");
      return '<li class="' + cls + '"' + (later ? ' aria-hidden="true"' : "") + ">" + side(f, "broker") +
        '<div class="msg ' + f.dir + '"><span class="arrow" role="img" aria-label="' + ARROW[f.dir][1] + '">' + ARROW[f.dir][0] +
        "</span><div><b>" + esc(f.title) + "</b>" + (f.tag ? '<em>' + esc(f.tag) + "</em>" : "") + '<span class="fields">' +
        f.fields.map(function (p) { return "<span>" + p[0] + " <b>" + p[1] + "</b></span>"; }).join(" ") +
        "</span></div></div>" + side(f, "app") + "</li>";
    }).join("");
  }

  var ROWS = {
    fill: [["Quantity", "qty"], ["Average price", "avgPx"], ["Executions", "executions"], ["Notional", "notional"]],
    cancel: [["Order status", "status"], ["Open quantity", "open"], ["Order to cancel", "next"]]
  };

  function verdict(el, value) {
    el.textContent = value;
    el.className = "verdict " + ({ PASS: "pass", FAIL: "fail" }[value] || "idle");
  }

  function renderResult() {
    var done = complete(), fill = state.id === "fill";
    var f = result.frames[state.shown - 1];
    var broker = done ? result.faulthex : "RUNNING";
    var test = done ? result.test : "WAITING";

    verdict($("v-broker"), broker); verdict($("v-broker2"), broker);
    verdict($("v-test"), test); verdict($("v-test2"), test);
    $("l-broker").textContent = $("l-broker2").textContent = fill ? "Broker scenario" : "Expected cancel";
    $("l-test").textContent = $("l-test2").textContent = "Application assertion";

    var why;
    if (!done) why = "The scenario is still running.";
    else if (fill) why = "The broker sent every report in the scenario. FaultHex cannot see the application's position, so it " +
      (result.test === "FAIL" ? "stays PASS while the application is wrong." : "would say PASS even if the application were wrong.") + " The FaultHex process exits 0.";
    else if (result.missed) why = "The scenario expects a second cancel, and none arrived: order A still works at the broker, and the application has not canceled it. FaultHex sees only the missing message, not the reason inside the application. The FaultHex process exits 1.";
    else why = "The second cancel arrived in time and names order A, the one still working. The FaultHex process exits 0.";
    $("why-broker").textContent = why;

    $("diag").hidden = !(done && result.missed);
    if (done && result.missed) {
      $("diag").textContent = "Step " + (result.missed.step + 1) + " of " + result.missed.count + ", the second expect (index " +
        result.missed.step + " in the JSON, counted from zero):\nno OrderCancelRequest within " + result.missed.within +
        " ms.\nReason: client_expectation, not_received.\nOrder A then: New, CumQty 0, LeavesQty 100.";
    }

    if (!done) why = fill ? "Your test compares the two columns after the last report." : "Your test can compare the order state after the run.";
    else if (fill) why = result.test === "FAIL"
      ? "Your test compared the application's position with the broker's book and found the bug. The test run (here <code>go test</code>) exits 1."
      : "Your test compared the application's position with the broker's book. They agree, and the test run (here <code>go test</code>) exits 0.";
    else if (result.missed) why = "Not needed to notice the missing request: FaultHex has already failed the run. The table shows what a look inside the application would add.";
    else why = "Your test compared the application's order with the broker's book. Both say Canceled.";
    $("why-test").innerHTML = why;

    $("col-app").textContent = TEXT[state.id].app;
    $("table").innerHTML = ROWS[state.id].map(function (r) {
      var x = f.broker[r[1]], y = f.app[r[1]];
      var bad = fill ? x !== y : (r[1] === "next" && x !== y);
      return '<tr><th scope="row">' + r[0] + "</th><td>" + x + "</td><td" + (bad ? ' class="bad"' : "") + ">" + y + "</td></tr>";
    }).join("");
    $("table-note").textContent = fill ? "" :
      "Broker's book: the FIX OrdStatus, where New means the order is working. Application: its internal state in this simulation; FaultHex sees only the FIX messages.";
    $("table-note").hidden = fill;
    var other = $("to-other"), local = $("to-local");
    other.setAttribute("href", fill ? "#demo-cancel" : "#demo-fill");
    other.setAttribute("data-goto", fill ? "cancel" : "fill");
    other.textContent = fill ? "See FaultHex catch a missing cancel request\u00a0→" : "See your test catch a fill booked twice\u00a0→";
    local.setAttribute("href", fill ? "#repeat" : "#own");
    local.textContent = fill ? "Run the 100/140 test yourself" : "Test your own client";

    /* Announce a verdict only once the run is complete. */
    $("live").textContent = !done ? "" : fill
      ? "Broker scenario " + broker + ". Application assertion " + test + ". Broker " + f.broker.qty + ", application " + f.app.qty + "."
      : "Expected cancel " + broker + ". Application assertion " + test + ".";
  }

  function renderControls() {
    var t = TEXT[state.id], o = opts();
    ["fault", "careful"].forEach(function (k) {
      $(k).setAttribute("aria-checked", String(o[k]));
      $(k + "-label").textContent = t[k];
      $(k + "-hint").textContent = t[k + "Hint"];
    });
    $("expected").textContent = t.expected;
    $("head-app").textContent = t.app;
    $("fix-note").innerHTML = t.fix;
    var noop = state.id === "cancel" && !o.fault;
    $("note").hidden = !noop;
    $("note").textContent = noop ? "Without a Pending Cancel there is nothing to misread, so the application switch changes nothing here." : "";
    $("next").textContent = complete() ? "Step from start" : "Next step";
    root.querySelectorAll('[role="tab"]').forEach(function (tab) {
      var on = tab.dataset.case === state.id;
      tab.setAttribute("aria-selected", String(on));
      tab.tabIndex = on ? 0 : -1;
      if (on) $("panel").setAttribute("aria-labelledby", tab.id);
    });
    if (complete()) root.removeAttribute("data-stepping"); else root.setAttribute("data-stepping", "");
  }

  function render() {
    renderControls();
    renderJson();
    renderLadder();
    renderResult();
  }

  function stop() {
    clearTimeout(timer);
    timer = null;
    root.removeAttribute("data-running");
  }

  /* Copy feedback belongs to one scenario file: any change of case or setup clears it. */
  var copyTimer = null, copyToken = 0;
  function clearCopy() {
    copyToken += 1;
    clearTimeout(copyTimer);
    copyTimer = null;
    $("copy-msg").textContent = "";
    $("manual").hidden = true;
  }

  /* Any change of the setup ends a running animation and shows the new outcome. */
  function settle() {
    stop();
    clearCopy();
    result = MODEL.run(state.id, opts());
    state.shown = result.frames.length;
    render();
  }

  function play() {
    stop();
    state.shown = 1;
    render();
    root.setAttribute("data-running", "");
    (function tick() {
      timer = setTimeout(function () {
        state.shown += 1;
        render();
        if (state.shown < result.frames.length) tick(); else stop();
      }, 900);
    })();
  }

  $("fault").addEventListener("click", function () { opts().fault = !opts().fault; settle(); });
  $("careful").addEventListener("click", function () { opts().careful = !opts().careful; settle(); });
  $("run").addEventListener("click", play);
  $("next").addEventListener("click", function () {
    stop();
    state.shown = complete() ? 1 : state.shown + 1;
    render();
  });
  $("reset").addEventListener("click", function () {
    config[state.id] = { fault: DEFAULTS.fault, careful: DEFAULTS.careful };
    settle();
  });

  var tabs = Array.prototype.slice.call(root.querySelectorAll('[role="tab"]'));
  function select(id) {
    if (id === state.id) return;
    state.id = id;
    settle();
  }
  tabs.forEach(function (tab, i) {
    tab.addEventListener("click", function () { select(tab.dataset.case); });
    tab.addEventListener("keydown", function (e) {
      var to = { ArrowRight: i + 1, ArrowLeft: i - 1, Home: 0, End: tabs.length - 1 }[e.key];
      if (to === undefined) return;
      e.preventDefault();
      var next = tabs[(to + tabs.length) % tabs.length];
      select(next.dataset.case);
      next.focus();
    });
  });
  document.querySelectorAll("[data-goto]").forEach(function (a) {
    a.addEventListener("click", function (e) {
      var hash = a.getAttribute("href"); /* read first: select() points this link at the other example */
      e.preventDefault();
      select(a.getAttribute("data-goto"));
      history.pushState(null, "", hash);
      document.querySelector(hash).scrollIntoView();
      root.querySelector('[role="tab"][aria-selected="true"]').focus({ preventScroll: true });
    });
  });

  /* #demo-fill and #demo-cancel open that case. */
  function fromHash() {
    var id = { "#demo-fill": "fill", "#demo-cancel": "cancel" }[location.hash];
    if (id) select(id);
  }
  window.addEventListener("hashchange", fromHash);

  $("copy").addEventListener("click", function () {
    clearCopy();
    var token = copyToken;
    var text = JSON.stringify(scenario(state.id, opts()), null, 2) + "\n";
    function say(msg) {
      if (token !== copyToken) return; /* the case or the setup changed meanwhile */
      $("copy-msg").textContent = msg;
      copyTimer = setTimeout(function () { if (token === copyToken) $("copy-msg").textContent = ""; }, 4000);
    }
    function manual() {
      if (token !== copyToken) return;
      $("manual-text").value = text;
      $("manual").hidden = false;
      $("manual-text").focus();
      $("manual-text").select();
      say("Copy failed");
    }
    function fallback() {
      if (token !== copyToken) return;
      var area = document.createElement("textarea");
      area.value = text;
      area.setAttribute("readonly", "");
      area.style.cssText = "position:fixed;top:0;opacity:0";
      document.body.appendChild(area);
      area.select();
      var ok = false;
      try { ok = document.execCommand("copy"); } catch (e) { /* reported below */ }
      area.remove();
      $("copy").focus();
      if (ok) say("Copied " + CASES[state.id].name + ".json"); else manual();
    }
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(text).then(function () { say("Copied " + CASES[state.id].name + ".json"); }, fallback);
    } else fallback();
  });

  /* On a phone the JSON starts folded; its summary stays visible. */
  if (window.matchMedia && window.matchMedia("(max-width: 700px)").matches) $("code").open = false;

  root.classList.add("live");
  settle();
  fromHash();

  /* On a narrow screen the longer routes start folded. A link to a route opens it. */
  if (window.matchMedia && window.matchMedia("(max-width: 820px)").matches) {
    document.querySelectorAll("details.route").forEach(function (d) { d.open = false; });
  }
  function openRoute(hash) {
    var d = /^#[\w-]+$/.test(hash) && document.querySelector("details.route" + hash);
    if (d) d.open = true;
    return d;
  }
  document.addEventListener("click", function (e) {
    var a = e.target.closest && e.target.closest('a[href^="#"]');
    if (a) openRoute(a.getAttribute("href"));
  });
  window.addEventListener("hashchange", function () { openRoute(location.hash); });
  var linked = openRoute(location.hash);
  if (linked) linked.scrollIntoView();

  /* Commands for one system at a time. The guess from the browser is only the first choice; both downloads stay visible. */
  var picks = Array.prototype.slice.call(document.querySelectorAll("[data-pick]"));
  function pickSystem(os) {
    document.getElementById("download").setAttribute("data-show", os);
    picks.forEach(function (b) { b.setAttribute("aria-pressed", String(b.getAttribute("data-pick") === os)); });
    document.querySelectorAll("[data-get]").forEach(function (a) { a.classList.toggle("primary", a.getAttribute("data-get") === os); });
  }
  if (picks.length) {
    picks.forEach(function (b) { b.addEventListener("click", function () { pickSystem(b.getAttribute("data-pick")); }); });
    document.querySelectorAll("[data-get]").forEach(function (a) { a.addEventListener("click", function () { pickSystem(a.getAttribute("data-get")); }); });
    pickSystem(/Windows/.test(navigator.userAgent) ? "windows" : "linux");
  }

  /* Copy buttons of the command blocks. One line of the block is one line of the clipboard. */
  document.querySelectorAll(".cmds").forEach(function (box) {
    var button = box.querySelector("[data-copy]"), msg = box.querySelector(".copy-msg"), code = box.querySelector("code"), clear = null;
    var text = Array.prototype.map.call(code.children, function (l) { return l.textContent; }).join("\n") + "\n";
    function say(t) {
      msg.textContent = t;
      clearTimeout(clear);
      clear = setTimeout(function () { msg.textContent = ""; }, 4000);
    }
    function pick() {
      var range = document.createRange(), sel = getSelection();
      range.selectNodeContents(code);
      sel.removeAllRanges();
      sel.addRange(range);
      say("Copy failed. The commands are selected: copy them by hand");
    }
    button.addEventListener("click", function () {
      msg.textContent = "";
      if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(text).then(function () { say("Copied"); }, pick);
      else pick();
    });
  });
  document.documentElement.classList.add("js");
})();
