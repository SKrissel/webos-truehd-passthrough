(function () {
  'use strict';
  var texts = {
    en: {
      loading: 'Checking …', on: 'TrueHD is passed through', off: 'TrueHD is switched off', partial: 'Only partly switched on',
      foreign: 'The test version is active', switchingOn: 'Switching on …', switchingOff: 'Switching off …', failed: 'That did not work',
      unsupported: 'This TV is not supported', unsupportedHint: 'Its media files are unknown to the app, for example after a webOS update. Nothing is changed.',
      noRoot: 'No root access', noRootHint: 'The app needs the Homebrew Channel with root access.',
      offHint: 'The TV runs with its original files.', partialHint: 'Switch it off and on again.', foreignHint: 'Switch it on here to use the version of this app.',
      neverPlayed: 'No TrueHD film played since the last restart.',
      last: 'Last film: {what}, {length}, {quality}', atmos: 'TrueHD Atmos', plain: 'TrueHD', clean: 'no sound lost', lost: '{n} sound blocks lost',
      lastProblem: 'Last film: {what}, {length}, then {problem}', lastSilent: 'Last film: {what}, {problem}',
      problemDecoded: 'decoded by the TV, not passed through (TV speakers?)', problemWatchdog: 'silent because the sound output got stuck',
      power: 'TrueHD passthrough', powerHint: 'Switching ends a running playback.',
      autostart: 'Switch on with the TV', autostartHint: 'After a webOS update it stays off by itself.',
      autostartBlocked: 'Paused: the last start of the TV was interrupted. Select to allow it again.',
      starting: 'Switching on shortly …', startingHint: 'The TV is still starting up.',
      tracks: 'Audio tracks in the right order', tracksHint: 'So that Jellyfin plays the track you choose. Off: apps that choose no track start with the default track again.',
      how: 'How does it work?', howHint: 'What the app changes on the TV, and why',
      help: [
        ['The problem', 'Out of the box, the player of this TV cannot handle Dolby TrueHD. The Jellyfin server then converts it to AAC, and Atmos is lost. The eARC output of the TV could carry TrueHD, though: it does so for devices on its HDMI inputs.'],
        ['What the app adds', 'A small plugin for the player of the TV. It packs TrueHD into MAT frames, the form in which TrueHD travels over HDMI and eARC, and hands them to the audio output past the decoder. That is the same way the TV passes on Dolby Digital Plus. The sound system unpacks it and plays Dolby Atmos.'],
        ['What changes on the TV', 'For the player to use the plugin, five files of the TV need a few different bytes. Three LG decoder libraries accept TrueHD on the path they use for DTS, the list of player plugins gets an entry for the plugin, and the track sorting of the player changes (see below). The app copies the originals to /home/root/truehd, changes the copies there and lays them over the originals with bind mounts. Nothing in the system is overwritten: switching off or restarting the TV removes the mounts.'],
        ['Safety', 'Before it switches on, the app checks every original file by its checksum. If one is different, for example after a webOS update, it stays off. The plugin only feeds the audio output while the TV passes sound unmixed over eARC, and it stops for the current film if the output gets stuck. If the TV restarts within 90 seconds of an autostart, the autostart pauses until you allow it again.'],
        ['Audio tracks', 'The player of the TV moves the default track to the front, but Jellyfin counts the tracks in file order, so the wrong track could play. With “Audio tracks in the right order” the player keeps the file order. Apps that choose no track then start with the first track of the file instead of the default one.'],
        ['Notice and details', 'The plugin writes a small status file while it plays. The notice and the line about the last film come from there. On the right, the details list every step the app took.'],
        ['Limits', 'Made for and tested on an LG G4 with webOS 11.2.0 and a Sonos Arc, with TrueHD Atmos at 48 kHz. Other models or webOS versions need their own recipe, until then the app stays off. It needs root access through the Homebrew Channel. TrueHD is only passed through over eARC: with the TV speakers, the TV decodes it itself, and the app says so.']
      ],
      notice: 'Notice when playing', noticeHint: 'A short message on the TV when a film starts with TrueHD, or when it is not passed through.',
      logTitle: 'Details: what the app did last', noLog: 'Nothing yet',
      noteOn: 'In the Jellyfin app, switch on “TrueHD”. Leave “DTS” on as well: otherwise films that also have a DTS track may play the wrong track.',
      noteOff: 'While it is off, switch off “TrueHD” in the Jellyfin app, or films with TrueHD stay silent.'
    },
    de: {
      loading: 'Wird geprüft …', on: 'TrueHD wird durchgereicht', off: 'TrueHD ist ausgeschaltet', partial: 'Nur teilweise eingeschaltet',
      foreign: 'Die Testversion ist aktiv', switchingOn: 'Wird eingeschaltet …', switchingOff: 'Wird ausgeschaltet …', failed: 'Das hat nicht geklappt',
      unsupported: 'Dieser TV wird nicht unterstützt', unsupportedHint: 'Die App kennt seine Mediendateien nicht, zum Beispiel nach einem webOS-Update. Es wird nichts verändert.',
      noRoot: 'Kein Root-Zugriff', noRootHint: 'Die App braucht den Homebrew Channel mit Root-Zugriff.',
      offHint: 'Der TV läuft mit seinen Originaldateien.', partialHint: 'Bitte einmal aus- und wieder einschalten.', foreignHint: 'Hier einschalten, um die Version dieser App zu nutzen.',
      neverPlayed: 'Seit dem letzten Neustart lief noch kein TrueHD-Film.',
      last: 'Letzter Film: {what}, {length}, {quality}', atmos: 'TrueHD Atmos', plain: 'TrueHD', clean: 'kein Ton verloren', lost: '{n} Tonblöcke verloren',
      lastProblem: 'Letzter Film: {what}, {length}, dann {problem}', lastSilent: 'Letzter Film: {what}, {problem}',
      problemDecoded: 'vom TV dekodiert, nicht durchgereicht (TV-Lautsprecher?)', problemWatchdog: 'stumm, weil der Tonausgang hing',
      power: 'TrueHD durchreichen', powerHint: 'Beim Umschalten endet eine laufende Wiedergabe.',
      autostart: 'Mit dem TV einschalten', autostartHint: 'Nach einem webOS-Update bleibt es von selbst aus.',
      autostartBlocked: 'Angehalten: Der letzte Start des TVs wurde unterbrochen. Auswählen, um ihn wieder zu erlauben.',
      starting: 'Wird gleich eingeschaltet …', startingHint: 'Der TV startet noch.',
      tracks: 'Tonspuren in richtiger Reihenfolge', tracksHint: 'Damit Jellyfin die gewählte Spur spielt. Aus: Apps ohne eigene Auswahl starten wieder mit der Standardspur.',
      how: 'Wie funktioniert das?', howHint: 'Was die App am TV ändert, und warum',
      help: [
        ['Das Problem', 'Ab Werk kann der Player dieses TVs nichts mit Dolby TrueHD anfangen. Der Jellyfin-Server wandelt es dann in AAC um, und Atmos geht verloren. Dabei könnte der eARC-Ausgang des TVs TrueHD übertragen: Für Geräte an seinen HDMI-Eingängen tut er das auch.'],
        ['Was die App ergänzt', 'Ein kleines Plugin für den Player des TVs. Es verpackt TrueHD in MAT-Rahmen, die Form, in der TrueHD über HDMI und eARC reist, und reicht sie am Decoder vorbei an den Tonausgang. Auf demselben Weg gibt der TV auch Dolby Digital Plus weiter. Die Soundanlage packt es aus und spielt Dolby Atmos.'],
        ['Was sich am TV ändert', 'Damit der Player das Plugin nutzt, brauchen fünf Dateien des TVs ein paar andere Bytes. Drei Decoder-Bibliotheken von LG nehmen TrueHD auf dem Weg an, den sie sonst für DTS nutzen, die Liste der Player-Plugins bekommt einen Eintrag für das Plugin, und die Spursortierung des Players ändert sich (siehe unten). Die App kopiert die Originale nach /home/root/truehd, ändert dort die Kopien und legt sie per Bind-Mount über die Originale. Im System wird nichts überschrieben: Ausschalten oder ein Neustart des TVs nimmt die Mounts wieder weg.'],
        ['Sicherheit', 'Vor dem Einschalten prüft die App jede Originaldatei anhand ihrer Prüfsumme. Weicht eine ab, zum Beispiel nach einem webOS-Update, bleibt sie aus. Das Plugin beliefert den Tonausgang nur, solange der TV den Ton ungemischt über eARC weitergibt, und hört für den laufenden Film auf, wenn der Ausgang hängt. Startet der TV innerhalb von 90 Sekunden nach einem Autostart neu, pausiert der Autostart, bis du ihn wieder erlaubst.'],
        ['Tonspuren', 'Der Player des TVs zieht die Standardspur nach vorn, Jellyfin zählt die Spuren aber in Dateireihenfolge. So konnte die falsche Spur laufen. Mit „Tonspuren in richtiger Reihenfolge“ behält der Player die Dateireihenfolge. Apps, die keine Spur auswählen, starten dann mit der ersten Spur der Datei statt mit der Standardspur.'],
        ['Hinweis und Details', 'Das Plugin schreibt beim Abspielen eine kleine Statusdatei. Daraus kommen der Hinweis und die Zeile zum letzten Film. Rechts in den Details steht jeder Schritt, den die App gemacht hat.'],
        ['Grenzen', 'Gebaut für und getestet mit einem LG G4 mit webOS 11.2.0 und einer Sonos Arc, mit TrueHD Atmos in 48 kHz. Andere Modelle oder webOS-Versionen brauchen ein eigenes Rezept, bis dahin bleibt die App aus. Sie braucht Root-Zugriff über den Homebrew Channel. TrueHD wird nur über eARC durchgereicht: Mit den TV-Lautsprechern dekodiert der TV es selbst, und die App sagt das.']
      ],
      notice: 'Hinweis beim Abspielen', noticeHint: 'Eine kurze Meldung am TV, wenn ein Film mit TrueHD startet oder nicht durchgereicht wird.',
      logTitle: 'Details: Was die App zuletzt gemacht hat', noLog: 'Noch nichts',
      noteOn: 'In der Jellyfin-App „TrueHD“ einschalten. „DTS“ auch eingeschaltet lassen: sonst kann bei Filmen, die auch eine DTS-Spur haben, die falsche Spur laufen.',
      noteOff: 'Solange es aus ist, schalte in der Jellyfin-App „TrueHD“ aus. Sonst bleiben Filme mit TrueHD stumm.'
    }
  };
  var lang = /^de/i.test(navigator.language) ? texts.de : texts.en;
  window.t = function (key, values) {
    var text = lang[key];
    return typeof text === 'string' ? text.replace(/\{(\w+)\}/g, function (_, name) { return values[name]; }) : text;
  };
})();
