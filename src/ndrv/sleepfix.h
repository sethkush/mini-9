#ifndef OS9LIVES_SLEEPFIX_H
#define OS9LIVES_SLEEPFIX_H
/* Makes OS 9's real sleep work on the Mac mini G4; see sleepfix.c. Call at
 * the card's sleep demand. Does nothing on any other machine. */
void SleepFixApply(void);
void SleepFixBootCheck(void);
/* Log what the fixes did at the wake just past. */
void SleepFixReport(void);
#endif
