#pragma once
#include "editor/EditorApi.h"
#include <glm/glm.hpp>

struct SplatEditor;
namespace splat_mcp {
using splat_editor::Json;
using splat_editor::EditorApi;
void registerEditorTools(EditorApi& api,SplatEditor* editor);
void proxyTools(EditorApi& registry,SplatEditor* editor);
void selectorTools(EditorApi& registry,SplatEditor* editor);
inline Json object(Json properties=Json::object(), Json required=Json::array()) {
    return {{"type","object"},{"properties",properties},{"required",required},{"additionalProperties",false}};
}
inline Json num(double lo, double hi) { return {{"type","number"},{"minimum",lo},{"maximum",hi}}; }
inline Json integer(int lo,int hi) { return {{"type","integer"},{"minimum",lo},{"maximum",hi}}; }
inline Json boolean() { return {{"type","boolean"}}; }
inline Json oneOf(Json values) { return {{"type","string"},{"enum",values}}; }
inline Json arrayOf(Json item,int minCount,int maxCount) {
    return {{"type","array"},{"items",item},{"minItems",minCount},{"maxItems",maxCount}};
}
inline Json xyz(double lo=-1e9,double hi=1e9) { return arrayOf(num(lo,hi),3,3); }
template<class V> Json vec(const V& v) { return Json::array({v.x,v.y,v.z}); }
inline glm::vec3 readVec(const Json& v) { return {v.at(0).get<float>(),v.at(1).get<float>(),v.at(2).get<float>()}; }
} // namespace splat_mcp
