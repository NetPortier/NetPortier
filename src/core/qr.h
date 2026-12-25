// QR code d'une URL courte : octets, correction M, versions 1 à 10.
// Essai : mêmes matrices que test/qr_reference.py, module par module.
#pragma once
#include <string>
#include <vector>

#include "util.h"

struct Qr {
  int size = 0;             // 0 : texte trop long
  std::vector<bool> mod;    // ligne par ligne, true = sombre
  bool at(int x, int y) const { return mod[y * size + x]; }
};

Qr qrEncode(const std::string& text);
void qrSvg(const Qr& q, Buf& out);
