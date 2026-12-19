/* os9lives -- MacsBug macros: on any crash, write a crash log and restart.
 *
 * Goes in System Folder:Preferences:MacsBug Preferences (`harnessctl install
 * build/os9lives-macsbug.bin macsbug`), with MacsBug itself in the System
 * Folder. Format: 'mxbm' = a macro count, then name and expansion as Pascal
 * strings (MacsBug's own TMPL 1000).
 *
 *   FIRSTTIME  DX OFF;G    Debugger() and DebugStr() calls are ignored, so an
 *                          extension that calls them in passing cannot send
 *                          the Mac round a restart loop. Real crashes still
 *                          enter MacsBug.
 *   EVERYTIME  StdLog;RS   Apple's standard crash report, appended to the file
 *                          StdLog, then restart. The harness comes back and
 *                          `harnessctl fetch` brings the log over.
 */
data 'mxbm' (128, "os9lives crash handling") {
	$"0002"
	$"09" "FIRSTTIME"  $"08" "DX OFF;G"
	$"09" "EVERYTIME"  $"09" "StdLog;RS"
};
