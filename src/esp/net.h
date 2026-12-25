#pragma once
#include <string>

bool startHttp(bool setup);  // port 80 ; setup : page de premier réglage seule
bool startHttps();           // port 443, certificat installé ou auto-signé
bool rebootRequested();
void say(const char* text);  // toutes les prises USB de la carte
