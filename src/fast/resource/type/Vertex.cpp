#include "fast/resource/type/Vertex.h"
#include "fast/interpreter.h"
#include "libultraship/libultra/gbi.h"

namespace Fast {
Vertex::Vertex() : Resource(std::shared_ptr<Ship::ResourceInitData>()) {
}

Vertex::~Vertex() {
    Interpreter::StaticGeometryChanged(VertexList.data(), VertexList.size() * sizeof(Vtx));
}

Vtx* Vertex::GetPointer() {
    return VertexList.data();
}

size_t Vertex::GetPointerSize() {
    return VertexList.size() * sizeof(Vtx);
}
} // namespace Fast
