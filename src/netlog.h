// Netwerklog: SD:/gcsh/netlog.txt. Eén regel per geslaagde start; bij problemen ook de toestand van de adapter.
#pragma once
#include <gccore.h>
void netlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // mag vanaf elke draad
void netlog_devices(void);   // welke apparaten antwoorden op de EXI-bus
void netlog_wait_adapter(void);   // voor if_config: wacht (max 2 s) tot de adapter op SP1 goed antwoordt
void netlog_adapter(void);   // registers van de W5500 (link, verkeer)
int netlog_link(void);       // 1 = link, 0 = geen link, -1 = onbekend (geen W5500 of bus bezet)
void netlog_init(void);      // voor de eerste regel aanroepen
void netlog_flush(void);     // naar de SD (doet niets zonder SD; de tekst blijft dan bewaard)
