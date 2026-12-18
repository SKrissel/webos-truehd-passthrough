(function () {
  'use strict';
  var BACK = 461, ESC = 27, UP = 38, DOWN = 40;
  var $ = function (id) { return document.getElementById(id); };
  var rows = [$('power'), $('tracks'), $('autostart'), $('notice'), $('how'), $('log')];
  var SCROLL = 150;
  var status = null;    // last answer of the TV
  var problem = null;   // {headline, subline} of the last failure
  var busy = null;      // headline while something is being changed

  function label(row, title, hint) {
    row.querySelector('b').textContent = title;
    row.querySelector('i').textContent = hint;
  }

  function length(seconds) {
    if (seconds < 60) return seconds + ' s';
    var m = Math.round(seconds / 60);
    return m < 60 ? m + ' min' : Math.floor(m / 60) + ' h ' + m % 60 + ' min';
  }

  function lastFilm() {
    if (!status.last_start && !status.last_problem) return t('neverPlayed');
    var what = t(status.last_atmos === '1' ? 'atmos' : 'plain');
    if (status.last_problem === 'decoded' || status.last_problem === 'watchdog') {
      var problem = t(status.last_problem === 'decoded' ? 'problemDecoded' : 'problemWatchdog');
      return +status.last_seconds ? t('lastProblem', { what: what, length: length(+status.last_seconds), problem: problem })
        : t('lastSilent', { what: what, problem: problem });
    }
    return t('last', {
      what: what, length: length(+status.last_seconds),
      quality: status.last_lost === '0' ? t('clean') : t('lost', { n: status.last_lost })
    });
  }

  // Which texts and which color describe the current situation
  function view() {
    if (busy) return ['busy', busy, ''];
    if (problem) return ['bad', problem.headline, problem.subline];
    if (!status) return ['busy', t('loading'), ''];
    if (status.waiting === '1') return ['busy', t('starting'), t('startingHint')];
    if (status.state === 'on') return [status.last_problem ? 'warn' : 'on', t('on'), lastFilm()];
    if (status.state === 'foreign') return ['', t('foreign'), t('foreignHint')];
    if (status.state === 'partial') return ['bad', t('partial'), t('partialHint')];
    if (status.supported === 'no') return ['bad', t('unsupported'), t('unsupportedHint')];
    return ['', t('off'), t('offHint')];
  }

  function render() {
    var v = view(), s = status || {};
    $('dot').className = v[0];
    $('headline').textContent = v[1];
    $('subline').textContent = v[2];
    $('version').textContent = s.version ? 'v' + s.version : '';
    label($('power'), t('power'), t('powerHint'));
    label($('autostart'), t('autostart'), t(s.autostart === 'blocked' ? 'autostartBlocked' : 'autostartHint'));
    label($('notice'), t('notice'), t('noticeHint'));
    label($('tracks'), t('tracks'), t('tracksHint'));
    label($('how'), t('how'), t('howHint'));
    $('logTitle').textContent = helpShown() ? t('how') : t('logTitle');
    $('power').classList.toggle('active', s.state === 'on' || s.state === 'partial');
    $('autostart').classList.toggle('active', s.autostart === 'on');
    $('notice').classList.toggle('active', s.notice !== 'off');
    $('tracks').classList.toggle('active', s.tracks !== 'off');
    var locked = !status || !!busy || status.waiting === '1';
    $('power').classList.toggle('disabled', locked || s.supported === 'no');
    $('autostart').classList.toggle('disabled', locked || (s.supported === 'no' && s.autostart === 'off'));
    $('notice').classList.toggle('disabled', locked);
    $('tracks').classList.toggle('disabled', locked || s.supported === 'no');
    $('note').textContent = status && !busy && s.supported !== 'no' ? t(s.state === 'on' || s.state === 'foreign' ? 'noteOn' : 'noteOff') : '';
    keepEnd();   // the texts above may have changed the height of the log
  }

  function fail(error) {
    problem = error.message === 'noRoot' ? { headline: t('noRoot'), subline: t('noRootHint') } : { headline: t('failed'), subline: error.message };
  }

  // While the TV is still starting, look again every few seconds until the autostart has run
  var again = null;
  function refresh() {
    clearTimeout(again);
    return ctl('status').then(function (r) { status = parseStatus(r.out); }).then(readLog).catch(function (e) { status = null; fail(e); }).then(function () {
      render();
      if (status && status.waiting === '1' && !document.hidden) again = setTimeout(function () { if (!busy) refresh(); }, 3000);
    });
  }

  // Newest lines at the bottom; the log stays there unless the user scrolled up
  var stick = true;
  function keepEnd() { if (stick) $('log').scrollTop = $('log').scrollHeight; }
  $('log').addEventListener('scroll', function () {
    var log = $('log');
    stick = log.scrollTop + log.clientHeight >= log.scrollHeight - 4;
  });
  function readLog() {
    return ctl('log 200').then(function (r) {
      $('log').textContent = r.out.trim() || t('noLog');
      keepEnd();
    });
  }

  function change(command, headline) {
    busy = headline;
    problem = null;
    render();
    ctl(command, 90000).then(function (r) {
      var error = /^(?:.* )?ERROR: (.*)$/m.exec(r.out);
      if (!r.ok || error) throw new Error(error ? error[1] : r.out.trim());
    }).catch(fail).then(refresh).then(function () { busy = null; render(); });
  }

  // The explanation takes the place of the log on the right; Back or the row brings the log back
  function helpShown() { return !$('help').hidden; }
  function showHelp(show) {
    if (!$('help').firstChild) {
      t('help').forEach(function (part) {
        var h = document.createElement('h2'), p = document.createElement('p');
        h.textContent = part[0];
        p.textContent = part[1];
        $('help').appendChild(h);
        $('help').appendChild(p);
      });
    }
    $('help').hidden = !show;
    $('log').hidden = show;
    $('how').classList.toggle('active', show);
    rows[rows.length - 1] = show ? $('help') : $('log');
    if (show) { $('help').scrollTop = 0; $('help').focus(); } else { $('how').focus(); keepEnd(); }
    render();
  }

  function choose(row) {
    if (row === $('how')) return showHelp(!helpShown());
    if (row === $('log') || row === $('help') || row.classList.contains('disabled')) return;
    if (row === $('power')) {
      var on = status.state === 'on' || status.state === 'partial';
      change(on ? 'off' : 'on', t(on ? 'switchingOff' : 'switchingOn'));
    } else if (row === $('tracks')) {
      change(status.tracks === 'off' ? 'tracks-on' : 'tracks-off', t('loading'));
    } else if (row === $('notice')) {
      change(status.notice === 'off' ? 'notice-on' : 'notice-off', t('loading'));
    } else {
      change(status.autostart === 'on' ? 'autostart-off' : 'autostart-on', t('loading'));
    }
  }

  // In the log or the explanation, up/down scroll; up at the top goes back to the rows
  function scrollPanel(panel, step) {
    if (step < 0 && panel.scrollTop <= 0) return false;
    panel.scrollBy({ top: step * SCROLL, behavior: 'smooth' });
    return true;
  }

  rows.concat($('help')).forEach(function (row) {
    row.addEventListener('click', function () { choose(row); });
    row.addEventListener('mouseenter', function () { row.focus(); });
  });
  document.addEventListener('keydown', function (e) {
    if (e.keyCode === BACK || e.keyCode === ESC) { e.preventDefault(); if (helpShown()) showHelp(false); else window.close(); return; }
    var step = e.keyCode === UP ? -1 : e.keyCode === DOWN ? 1 : 0;
    if (!step) return;
    e.preventDefault();
    var panel = rows[rows.length - 1];
    if (document.activeElement === panel && scrollPanel(panel, step)) return;
    var i = rows.indexOf(document.activeElement);
    rows[i < 0 ? 0 : Math.max(0, Math.min(rows.length - 1, i + step))].focus();
  });
  document.addEventListener('visibilitychange', function () { if (!document.hidden && !busy) refresh(); });

  rows[0].focus();
  render();
  refresh();
})();
