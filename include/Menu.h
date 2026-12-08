#pragma once

namespace Menu {
    void Install();
}

namespace FHBMenu {
    void Help(const char* description);
    bool SliderFloat(const char* label, float* value, float minimum, float maximum, const char* description);
    bool SliderInt(const char* label, int* value, int minimum, int maximum, const char* description);
    bool Checkbox(const char* label, bool* value, const char* description);
}
