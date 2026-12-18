// Runs init/truehd-ctl.sh as root through the Homebrew Channel.
(function () {
  'use strict';
  var HBC = 'luna://org.webosbrew.hbchannel.service/exec';
  var dir = decodeURIComponent(location.pathname).replace(/\/[^/]*$/, '');
  var pending = {};   // keeps a bridge alive until it answers
  var next = 0;

  function call(command, timeout) {
    return new Promise(function (resolve, reject) {
      if (!window.PalmServiceBridge) return reject(new Error('noRoot'));
      var id = next++, bridge = pending[id] = new PalmServiceBridge();
      var timer = setTimeout(function () { delete pending[id]; reject(new Error('timeout')); }, timeout);
      bridge.onservicecallback = function (message) {
        clearTimeout(timer);
        delete pending[id];
        resolve(JSON.parse(message));
      };
      bridge.call(HBC, JSON.stringify({ command: command }));
    });
  }

  // Resolves to {ok, out}. The service quits when idle; a call that never reached it is sent again.
  window.ctl = function (args, timeout, attempt) {
    if (!/^[\w./-]+$/.test(dir)) return Promise.reject(new Error('path'));
    return call('sh ' + dir + '/init/truehd-ctl.sh ' + args, timeout || 20000).then(function (r) {
      if (r.stdoutString === undefined) {
        if (/^(Message status unknown|Service does not exist)/.test(r.errorText || '') && (attempt || 0) < 3) {
          return new Promise(function (done) { setTimeout(done, 1000); }).then(function () { return window.ctl(args, timeout, (attempt || 0) + 1); });
        }
        throw new Error('noRoot');
      }
      return { ok: r.returnValue !== false, out: r.stdoutString };
    });
  };

  window.parseStatus = function (text) {
    var map = {};
    text.split('\n').forEach(function (line) {
      var i = line.indexOf('=');
      if (i > 0) map[line.slice(0, i)] = line.slice(i + 1);
    });
    return map;
  };
})();
