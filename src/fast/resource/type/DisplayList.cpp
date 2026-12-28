#include "fast/resource/type/DisplayList.h"
#include "fast/interpreter.h"
#include <memory>

namespace Fast {
DisplayList::DisplayList() : Resource(std::shared_ptr<Ship::ResourceInitData>()) {
}

DisplayList::~DisplayList() {
    Interpreter::StaticGeometryChanged(Instructions.data(), Instructions.size() * sizeof(Gfx));
    for (char* string : Strings) {
        free(string);
    }
}

Gfx* DisplayList::GetPointer() {
    return (Gfx*)Instructions.data();
}

size_t DisplayList::GetPointerSize() {
    return Instructions.size() * sizeof(Gfx);
}
} // namespace Fast
