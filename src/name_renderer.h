#pragma once

#include <Arduino.h>
#include "ystp01_encoder.h"

struct PersonName {
    const char* first;
    const char* last;
};

void renderLastNameImage(const PersonName& person, ystp01::Rgb* pixels);
void renderFullNameImage(const PersonName& person, ystp01::Rgb* pixels);
String displayName(const PersonName& person);
