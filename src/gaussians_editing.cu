
// CHECKLICENSE
// much stuff from https://github.com/mkkellogg/GaussianSplats3D/blob/main/LICENSE
// (MIT license)

#define CUB_DISABLE_BF16_SUPPORT

#define GLM_FORCE_CUDA
#define CUDA_VERSION 12000

namespace std{
	using size_t = ::size_t;
};

using namespace std;

#include "./libs/glm/glm/glm.hpp"
#include "./libs/glm/glm/gtc/matrix_transform.hpp"
// #include "./libs/glm/glm/gtc/matrix_access.hpp"
#include "./libs/glm/glm/gtx/transform.hpp"
#include "./libs/glm/glm/gtc/quaternion.hpp"
#include "./libs/glm/glm/gtx/matrix_decompose.hpp"

#include "utils.cuh"
#include "editor/selection/SelectionRules.h"
#include "editor/selection/SpatialRules.h"
#include "HostDeviceInterface.h"
#include "math.cuh"

namespace cg = cooperative_groups;

using glm::ivec2;
using glm::vec2;
using glm::vec3;
using glm::vec4;
using glm::uvec3;
using glm::uvec4;
using glm::mat3;
using glm::mat4;
using glm::quat;
using glm::dot;
using glm::transpose;
using glm::inverse;

constexpr int VIEWMODE_DESKTOP = 0;
constexpr int VIEWMODE_DESKTOP_VR = 1;
constexpr int VIEWMODE_IMMERSIVE_VR = 2;
constexpr uint32_t BACKGROUND_COLOR = 0xff000000;
constexpr uint64_t DEFAULT_PIXEL = (uint64_t(Infinity) << 32) | BACKGROUND_COLOR;

__device__ uint64_t g_uclosest;

__device__ double g_x;
__device__ double g_y;
__device__ double g_z;
__device__ uint32_t g_numSelected;
__device__ bool dbg_bool;
__device__ uint32_t g_counter;

constexpr int dbgtile_x = 60;
constexpr int dbgtile_y = 50;

void setBit(void* buffer, uint32_t bitIndex){
	uint32_t wordIndex = bitIndex / 32;
	uint32_t localBitIndex = bitIndex % 32;

	uint32_t* bu32 = (uint32_t*)buffer;
	uint32_t mask = 1 << localBitIndex;

	atomicOr(&bu32[wordIndex], mask);
}

void clearBit(void* buffer, uint32_t bitIndex){
	uint32_t wordIndex = bitIndex / 32;
	uint32_t localBitIndex = bitIndex % 32;

	uint32_t* bu32 = (uint32_t*)buffer;
	uint32_t mask = ~(1 << localBitIndex);

	atomicAnd(&bu32[wordIndex], mask);
}

bool getBit(void* buffer, uint32_t bitIndex){
	uint32_t wordIndex = bitIndex / 32;
	uint32_t localBitIndex = bitIndex % 32;

	uint32_t* bu32 = (uint32_t*)buffer;

	uint32_t word = bu32[wordIndex];
	bool isSet = ((word >> localBitIndex) & 1) == 1;

	return isSet;
}

vec3 getRayDir(vec2 pixelCoord, RenderTarget target){

	// prepare rays
	vec3 origin = vec3(inverse(target.view) * vec4(0.0, 0.0, 0.0, 1.0));

	vec4 dir_00_projspace = vec4{-1.0f, -1.0f, 1.0f, 1.0f};
	vec4 dir_01_projspace = vec4{-1.0f,  1.0f, 1.0f, 1.0f};
	vec4 dir_10_projspace = vec4{ 1.0f, -1.0f, 1.0f, 1.0f};
	vec4 dir_11_projspace = vec4{ 1.0f,  1.0f, 1.0f, 1.0f};

	float right = 1.0f / target.proj[0][0];
	float up = 1.0f / target.proj[1][1];
	vec4 dir_00_worldspace = inverse(target.view) * vec4(-right, -up, -1.0f, 1.0f);
	vec4 dir_01_worldspace = inverse(target.view) * vec4(-right,  up, -1.0f, 1.0f);
	vec4 dir_10_worldspace = inverse(target.view) * vec4( right, -up, -1.0f, 1.0f);
	vec4 dir_11_worldspace = inverse(target.view) * vec4( right,  up, -1.0f, 1.0f);

	auto getRayDir = [&](float u, float v){
		float A_00 = (1.0f - u) * (1.0f - v);
		float A_01 = (1.0f - u) *         v;
		float A_10 =         u  * (1.0f - v);
		float A_11 =         u  *         v;

		vec3 dir = (
			A_00 * dir_00_worldspace +
			A_01 * dir_01_worldspace +
			A_10 * dir_10_worldspace +
			A_11 * dir_11_worldspace - vec4(origin, 1.0));
		dir = normalize(dir);

		return dir;
	};

	// auto mouse = args.mouseEvents;
	float u = pixelCoord.x / target.width;
	float v = pixelCoord.y / target.height;
	vec3 dir = getRayDir(u, v);

	return dir;
}



// Plan without modifying the scene. One warp owns each 32-row history word,
// including the last partial word. Never branch out before the ballots.
extern "C" __global__
void kernel_plan_selection(const uint32_t* flags, uint32_t count, splat_editor::SelectionOp operation,
                           uint32_t bits, uint32_t* plan) {
    const uint32_t i=blockIdx.x*blockDim.x+threadIdx.x;
    const uint32_t old=i<count ? flags[i] : 0;
    const bool change=i<count && splat_editor::changesRow(operation,old&FLAGS_SELECTED,old&FLAGS_DELETED);
    const uint32_t next=change ? old^bits : old;
    const uint32_t changed=__ballot_sync(0xffffffffu,change);
    const uint32_t selected=__ballot_sync(0xffffffffu,(next&(FLAGS_SELECTED|FLAGS_DELETED))==FLAGS_SELECTED);
    if ((i&31u)==0 && i<count) {
        plan[2+i/32]=changed;
        if (changed) atomicAdd(plan,__popc(changed));
        if (selected) atomicAdd(plan+1,__popc(selected));
    }
}

extern "C" __global__
void kernel_apply_selection(uint32_t* flags, uint32_t count, const uint32_t* words, uint32_t bits) {
    const uint32_t i=blockIdx.x*blockDim.x+threadIdx.x;
    if (i<count && (words[i/32]&(1u<<(i%32)))) flags[i]^=bits;
}

// Deselect all splats in model
extern "C" __global__
void kernel_deselect(CommonLaunchArgs args, GaussianData model, uint32_t* changedmask){
	int index = blockDim.x * blockIdx.x + threadIdx.x;

	if(index >= model.count) return;

	uint32_t flags = model.flags[index];
	uint32_t newFlags = flags;
	newFlags = newFlags & (~FLAGS_HIGHLIGHTED);
	newFlags = newFlags & (~FLAGS_HIGHLIGHTED_NEGATIVE);
	newFlags = newFlags & (~FLAGS_SELECTED);

	if(newFlags != flags){
		model.flags[index] = newFlags;

		if(changedmask){
			setBit(changedmask, index);
		}
	}
}

extern "C" __global__
void kernel_apply_colorCorrection(
	CommonLaunchArgs args, GaussianData model, ColorCorrection colorCorrection
){
	uint32_t index = cg::this_grid().thread_rank();
	if(index >= model.count) return;

	Color C = model.color[index];
	vec4 color = C.normalized();
	vec4 corrected = applyColorCorrection(color, colorCorrection);
	
	Color C_corrected = Color::fromNormalized(corrected);
	model.color[index] = C_corrected;
}

// Applies <transform> to all splats or <onlySelected> splats of the model. 
extern "C" __global__
void kernel_apply_transformation(
	CommonLaunchArgs args, GaussianData model, mat4 transform, 
	uint32_t first, uint32_t count,
	bool onlySelected
){

	uint32_t index = cg::this_grid().thread_rank();
	uint32_t splatIndex = index + first;

	if(splatIndex >= model.count) return;
	if(splatIndex >= first + count) return;

	if(onlySelected){
		// Select-all can leave a selection bit on deleted rows. Match the live
		// selection backed up by the editor so undo covers every transformed row.
		if((model.flags[splatIndex] & (FLAGS_SELECTED | FLAGS_DELETED)) != FLAGS_SELECTED) return;
	}

	vec3 d_scale;
	quat d_rotation;
	vec3 d_translation;
	vec3 d_skew;
	vec4 d_perspective;
	glm::decompose(transform, d_scale, d_rotation, d_translation, d_skew, d_perspective);
	d_rotation = glm::conjugate(d_rotation);

	{ // TRANSFORM POSITION
		vec3 pos = model.position[splatIndex];
		vec3 newPos = vec3(transform * vec4(pos, 1.0f));
		model.position[splatIndex] = newPos;
	}

	{ // ROTATION
		quat q = quat(
			model.quaternion[splatIndex].x,
			model.quaternion[splatIndex].y,
			model.quaternion[splatIndex].z,
			model.quaternion[splatIndex].w
		);

		q = d_rotation * q;
		float l = sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
		l = 1.0f;

		model.quaternion[splatIndex].x = q.w / l;
		model.quaternion[splatIndex].y = q.x / l;
		model.quaternion[splatIndex].z = q.y / l;
		model.quaternion[splatIndex].w = q.z / l;
	}

	if(model.shDegree > 0)
	{ // SPHERICAL HARMONICS
		mat3 rotation = glm::mat3_cast(d_rotation);
		
		int64_t offset = splatIndex * model.numSHCoefficients;
		vec3* shs = (vec3*)(model.sphericalHarmonics + offset);
		vec3 shs_transformed[15];
		rotateSH(model.shDegree, shs, shs_transformed, rotation);

		int numCoefficients = shDegreeToNumCoefficients(model.shDegree);
		memcpy(shs, shs_transformed, (numCoefficients - 1) * sizeof(vec3));
	}

	{
		vec3 scale = model.scale[splatIndex];
		scale = scale * d_scale;
		model.scale[splatIndex] = scale;
	}
}

__device__ uint32_t g_copyCounter;
extern "C" __global__
void kernel_copy_model(CommonLaunchArgs args, GaussianData source, GaussianData target, bool ignoreDeleted){

	auto grid = cg::this_grid();

	g_copyCounter = 0;

	// On host side, we prepared a target with memory for target.count bytes.
	// target.count may be smaller than source.count if we ignore deleted splats.
	// For safety, we explicitly check targetsplat[g_copyCounter] against target.count

	grid.sync();

	process(source.count, [&](int sourceIndex){

		if(ignoreDeleted){
			bool accept = (source.flags[sourceIndex] & FLAGS_DELETED) == 0;
			if(!accept) return;
		}

		uint32_t targetIndex = atomicAdd(&g_copyCounter, 1);

		if(targetIndex >= target.count){
			// ERROR
			if(targetIndex == target.count){
				printf("ERROR: Tried to copy, but allocated target model is too small\n");
			}
			return;
		}

		// now copy attributes
		target.position[targetIndex]   = source.position[sourceIndex];
		target.scale[targetIndex]      = source.scale[sourceIndex];
		target.quaternion[targetIndex] = source.quaternion[sourceIndex];
		target.color[targetIndex]      = source.color[sourceIndex];
		target.flags[targetIndex]      = source.flags[sourceIndex];
		// target.depth[targetIndex] = source.depth[sourceIndex];
	});

	grid.sync();

	if(grid.thread_rank() == 0){
		if(g_copyCounter != target.count){
			printf("ERROR: Number of (attempted) copied splats is different than number of allocated splats in copy.\n");
			printf("expected copies: %d, (attempted) copies: %d \n", target.count, g_copyCounter);
		}
	}

}

// The same hit test drives hover, desktop drags and the Editor API. All
// screen shapes use the last rendered camera and top-left pixel coordinates.
namespace {
using namespace splat_editor;

// Return the two screen-space radii and a unit direction for the major axis.
// This is the editor's Gaussian covariance projection, including the viewport
// scale and minimum EWA footprint. The screen-space Y axis points down.
bool selectionEllipse(const RenderTarget& t,const GaussianData& data,uint32_t i,
                      vec4 world,float scale,float minSize,vec2& axis,vec2& radii) {
    const vec4 q=data.quaternion[i];
    const vec3 s=data.scale[i];
    mat3 r=glm::mat3_cast(quat(q.x,q.y,q.z,q.w));
    r[0]*=s.x;
    r[1]*=s.y;
    r[2]*=s.z;
    const vec4 p=t.view*world;
    const float fx=.5f*t.width*t.proj[0][0],fy=.5f*t.height*t.proj[1][1];
    const bool ortho=t.projectionMode==PROJECTION_ORTHOGRAPHIC;
    const float z=ortho ? 1.f : p.z;
    const mat3 m=transpose(mat3(t.view*data.transform)*r);
    const vec3 jx=m*vec3(fx/z,0.f,ortho ? 0.f : -fx*p.x/(z*z));
    const vec3 jy=m*vec3(0.f,fy/z,ortho ? 0.f : -fy*p.y/(z*z));
    const float a=dot(jx,jx)+.3f,b=-dot(jx,jy),d=dot(jy,jy)+.3f;
    const float halfTrace=.5f*(a+d),diff=.5f*(a-d);
    const float term=sqrt(max(0.f,diff*diff+b*b));
    const float major=halfTrace+term,minor=max(0.f,halfTrace-term);
    const float pixels=sqrt(8.f*major);
    if (!(pixels>=minSize)) return false;
    // Choose the better-conditioned form, including axis-aligned splats.
    axis=a>=d ? vec2(major-d,b) : vec2(b,major-a);
    axis=dot(axis,axis)>0.f ? normalize(axis) : vec2(1.f,0.f);
    radii=scale*vec2(min(pixels,MAX_SCREENSPACE_SPLATSIZE),
                     min(sqrt(8.f*minor),MAX_SCREENSPACE_SPLATSIZE));
    return true;
}

bool spatialHit(const RenderTarget& t,const GaussianData& data,uint32_t i,
                const SpatialShape& shape,float splatScale) {
    const vec4 world=data.transform*vec4(data.position[i],1.f);
    if (shape.kind==ShapeKind::Sphere)
        return insideSphere(shape,world.x,world.y,world.z);
    const vec4 clip=t.proj*(t.view*world);
    ScreenPoint p;
    if (!projectedCenter(clip.x,clip.y,clip.w,t.width,t.height,p)) return false;
    const bool rectangle=shape.kind==ShapeKind::Rectangle;
    const bool inside=rectangle && insideRectangle(p,shape.points[0],shape.points[1]);
    if (rectangle && (inside || !shape.border)) return inside;
    vec2 axis{1,0},radii{0,0};
    if ((shape.border || shape.minSplatSizePx>0) &&
        !selectionEllipse(t,data,i,world,splatScale,shape.minSplatSizePx,axis,radii)) return false;
    if (shape.border && !rectangle) radii+=vec2(shape.radius);
    // A point lies in the projected ellipse iff it lies within the unit disk
    // after this transform. A brush expands both radii as in the desktop tool.
    auto local=[&](ScreenPoint pt) -> ScreenPoint {
        const float x=pt.x-p.x,y=pt.y-p.y;
        if (!shape.border) return {x,y};
        return {(axis.x*x+axis.y*y)/max(1e-6f,radii.x),
                (axis.x*y-axis.y*x)/max(1e-6f,radii.y)};
    };
    if (rectangle) {
        const auto a=shape.points[0],b=shape.points[1];
        const auto tl=local(a),tr=local({b.x,a.y}),br=local(b),bl=local({a.x,b.y});
        return touchesSegment(tl,tr,1.f) || touchesSegment(tr,br,1.f) ||
               touchesSegment(br,bl,1.f) || touchesSegment(bl,tl,1.f);
    }
    const float radius=shape.border ? 1.f : shape.radius;
    ScreenPoint prev=local(shape.points[0]);
    if (shape.count==1) return touchesSegment(prev,prev,radius);
    for (unsigned n=1;n<shape.count;++n) {
        const auto next=local(shape.points[n]);
        if (touchesSegment(prev,next,radius)) return true;
        prev=next;
    }
    return false;
}
} // namespace

extern "C" __global__
void kernel_spatial_hits(RenderTarget target,GaussianData model,
                         const __grid_constant__ splat_editor::SpatialShape shape,float splatScale,
                         splat_editor::SpatialMode mode,uint32_t* plan,bool accumulate,bool preview) {
    using namespace splat_editor;
    const uint32_t i=blockIdx.x*blockDim.x+threadIdx.x;
    const bool valid=i<model.count;
    const uint32_t old=valid ? model.flags[i] : 0;
    const bool previous=valid && accumulate && (plan[2+i/32]&(1u<<(i%32)));
    const bool hit=valid && (mode==SpatialMode::Restore || !(old&FLAGS_DELETED)) &&
                   (previous || spatialHit(target,model,i,shape,splatScale));
    if (plan) {
        const uint32_t hits=__ballot_sync(0xffffffffu,hit);
        if (!(i&31u) && valid) plan[2+i/32]=hits;
    }
    if (preview && valid) {
        uint32_t flags=old&~(FLAGS_HIGHLIGHTED|FLAGS_HIGHLIGHTED_NEGATIVE);
        if (hit) flags|=mode==SpatialMode::Subtract ? FLAGS_HIGHLIGHTED_NEGATIVE : FLAGS_HIGHLIGHTED;
        else if ((mode==SpatialMode::Replace || mode==SpatialMode::Intersect) && (old&FLAGS_SELECTED))
            flags|=FLAGS_HIGHLIGHTED_NEGATIVE;
        if (flags!=old) model.flags[i]=flags;
    }
}

// Convert the union of hits to the exact immutable XOR mask in place. All
// lanes participate in the ballots, including a partial final word.
extern "C" __global__
void kernel_plan_spatial(uint32_t* flags,uint32_t count,splat_editor::SpatialMode mode,
                         uint32_t bits,uint32_t* plan,uint32_t* clear) {
    const uint32_t i=blockIdx.x*blockDim.x+threadIdx.x;
    const uint32_t old=i<count ? flags[i] : 0;
    const bool hit=i<count && (plan[2+i/32]&(1u<<(i%32)));
    const uint32_t delta=i<count ? splat_editor::spatialDelta(mode,old,hit,FLAGS_SELECTED,FLAGS_DELETED) : 0;
    const uint32_t next=old^delta;
    if (i<count && (old&(FLAGS_HIGHLIGHTED|FLAGS_HIGHLIGHTED_NEGATIVE)))
        flags[i]=old&~(FLAGS_HIGHLIGHTED|FLAGS_HIGHLIGHTED_NEGATIVE);
    const uint32_t changed=__ballot_sync(0xffffffffu,delta&bits);
    const uint32_t selected=__ballot_sync(0xffffffffu,(next&(FLAGS_SELECTED|FLAGS_DELETED))==FLAGS_SELECTED);
    const uint32_t deselected=__ballot_sync(0xffffffffu,delta&FLAGS_SELECTED);
    if (!(i&31u) && i<count) {
        plan[2+i/32]=changed;
        if (changed) atomicAdd(plan,__popc(changed));
        if (selected) atomicAdd(plan+1,__popc(selected));
        if (clear) {
            clear[2+i/32]=deselected;
            if (deselected) atomicAdd(clear,__popc(deselected));
            if (deselected&~changed) atomicAdd(clear+1,__popc(deselected&~changed));
        }
    }
}

extern "C" __global__
void kernel_select_vr(
	CommonLaunchArgs args, 
	GaussianData model,
	bool isTriggerPressed,
	mat4 controllerPose,
	uint32_t* changedmask
){
	auto grid = cg::this_grid();
	uint32_t index = grid.thread_rank();

	if(index >= model.count) return;

	const uint32_t flags = model.flags[index];
	uint32_t newFlags = flags;

	mat4 flip = mat4(
		1.0,  0.0, 0.0, 0.0,
		0.0,  0.0, 1.0, 0.0,
		0.0, -1.0, 0.0, 0.0,
		0.0,  0.0, 0.0, 1.0
	);

	bool intersectionMode = BRUSH_INTERSECTION_CENTER;
	intersectionMode = BRUSH_INTERSECTION_BORDER;

	vec3 d_scale;
	quat d_rotation;
	vec3 d_translation;
	vec3 d_skew;
	vec4 d_perspective;
	glm::decompose(model.transform, d_scale, d_rotation, d_translation, d_skew, d_perspective);
	d_rotation = glm::conjugate(d_rotation);

	mat4 mTranslate = translate(vec3{0.0f, 0.1f, 0.0f});
	mat4 mScale = scale(vec3{0.1f, 0.1f, 0.1f});
	mat4 mRot = glm::rotate(-140.0f * 3.1415f / 180.0f, vec3{ 1.0f, 0.0f, 0.0f });
	mat4 transform = mat4(flip * controllerPose) * mRot * mTranslate * mScale;

	vec3 controllerPos = vec3(transform * vec4{0.0f, 0.0f, 0.0f, 1.0f});
	float brushRadius = 0.1f;

	
	if(intersectionMode == BRUSH_INTERSECTION_CENTER){

		vec3 pos = model.position[index];
		vec3 worldPos = vec3(model.transform * vec4(pos, 1.0f));

		bool isInBrushRadius = length(controllerPos - worldPos) < brushRadius;

		if(isInBrushRadius){
			newFlags = newFlags | FLAGS_HIGHLIGHTED;
		}else{
			newFlags = newFlags & (~FLAGS_HIGHLIGHTED);
		}

		if(isTriggerPressed && isInBrushRadius && args.brush.mode == BRUSHMODE::SELECT){
			newFlags = newFlags | FLAGS_SELECTED;
		}else if(isTriggerPressed && isInBrushRadius && args.brush.mode == BRUSHMODE::ERASE){
			newFlags = newFlags | FLAGS_DELETED;
		}else if(isTriggerPressed && isInBrushRadius && args.brush.mode == BRUSHMODE::REMOVE_FLAGS){
			newFlags = newFlags & (~0b1001);
		}

	}else if(intersectionMode == BRUSH_INTERSECTION_BORDER){

		vec3 pos = model.position[index];
		vec3 worldPos = vec3(model.transform * vec4(pos, 1.0f));

		vec4 quat = model.quaternion[index];
		mat3 rotation = glm::mat3_cast(glm::quat(quat.x, quat.y, quat.z, quat.w));
		mat4 rot4 = mat4(rotation);
		rot4[3][3] = 1.0f;
		vec3 scale = model.scale[index];

		{ // apply the splat model's transformation
			glm::quat q = glm::quat(quat.x, quat.y, quat.z, quat.w);
			q = d_rotation * q;

			rotation = glm::mat3_cast(q);
			rot4 = mat4(rotation);
			rot4[3][3] = 1.0f;

			scale = scale * d_scale;
		}

		vec3 dx = /** world * **/ rot4 * vec4{scale.x, 0.0f, 0.0f, 0.0f};
		vec3 dy = /** world * **/ rot4 * vec4{0.0f, scale.y, 0.0f, 0.0f};
		vec3 dz = /** world * **/ rot4 * vec4{0.0f, 0.0f, scale.z, 0.0f};

		dx = {abs(dx.x), abs(dx.y), abs(dx.z)};
		dy = {abs(dy.x), abs(dy.y), abs(dy.z)};
		dz = {abs(dz.x), abs(dz.y), abs(dz.z)};

		vec3 size = {
			max(max(dx.x, dy.x), dz.x),
			max(max(dx.y, dy.y), dz.y),
			max(max(dx.z, dy.z), dz.z),
		};

		float d = length(controllerPos - worldPos);

		auto intersect = [](vec3 point, vec3 splatPos, vec3 basisVector1, vec3 basisVector2, vec3 basisVector3) -> bool{

			float a = length(basisVector1);
			float b = length(basisVector2);
			float c = length(basisVector3);

			vec3 pFrag = point - splatPos;
			float sA = dot(normalize(basisVector1), pFrag) / a;
			float sB = dot(normalize(basisVector2), pFrag) / b;
			float sC = dot(normalize(basisVector3), pFrag) / c;

			float w = sqrt(sA * sA + sB * sB + sC * sC);

			return w < 1.0f;
		};
		
		vec3 basisVector1 = vec3{1.0f, 0.0f, 0.0f} * size.x * 2.8f;
		vec3 basisVector2 = vec3{0.0f, 1.0f, 0.0f} * size.y * 2.8f;
		vec3 basisVector3 = vec3{0.0f, 0.0f, 1.0f} * size.z * 2.8f;

		// float diag = radius * 2.0f;
		float a = length(basisVector1);
		float b = length(basisVector2);
		float c = length(basisVector3);
		float a_outer = (a + brushRadius);
		float b_outer = (b + brushRadius);
		float c_outer = (c + brushRadius);

		bool intersects = intersect(controllerPos, worldPos, 
			a_outer * basisVector1 / a, 
			b_outer * basisVector2 / b, 
			c_outer * basisVector3 / c
		);

		if(intersects){
			newFlags = newFlags | FLAGS_HIGHLIGHTED;
		}else{
			newFlags = newFlags & (~FLAGS_HIGHLIGHTED);
		}

		if(isTriggerPressed && intersects && args.brush.mode == BRUSHMODE::SELECT){
			newFlags = newFlags | FLAGS_SELECTED;
		}else if(isTriggerPressed && intersects && args.brush.mode == BRUSHMODE::ERASE){
			newFlags = newFlags | FLAGS_DELETED;
		}else if(isTriggerPressed && intersects && args.brush.mode == BRUSHMODE::REMOVE_FLAGS){
			newFlags = newFlags & (~0b1001);
		}
	}

	if(newFlags != flags){
		model.flags[index] = newFlags;
		
		bool wasSelected = flags & FLAGS_SELECTED;
		bool isSelected = newFlags & FLAGS_SELECTED;
		bool wasDeleted = flags & FLAGS_DELETED;
		bool isDeleted = newFlags & FLAGS_DELETED;

		if(changedmask && (wasSelected != isSelected) | (wasDeleted != isDeleted)){
			setBit(changedmask, index);
		}
	}
}

extern "C" __global__
void kernel_clear_highlighting(CommonLaunchArgs args, GaussianData model){
	auto grid = cg::this_grid();
	uint32_t index = grid.thread_rank();

	if(index >= model.count) return;

	uint32_t flags = model.flags[index];

	flags = flags & ~FLAGS_HIGHLIGHTED;
	flags = flags & ~FLAGS_HIGHLIGHTED_NEGATIVE;

	model.flags[index] = flags;
}



extern "C" __global__
void kernel_paint_sphere(
	CommonLaunchArgs args, 
	GaussianData model,
	Color* stashedColors,
	vec3 spherePos,
	float radius,
	vec4 paintColor,
	int numTicks
){
	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int index = grid.thread_rank();

	if(index >= model.count) return;

	bool isDeleted = model.flags[index] & FLAGS_DELETED;
	if(isDeleted) return;

	vec3 pos = model.position[index];
	pos = vec3(model.transform * vec4{pos.x, pos.y, pos.z, 1.0f});

	float d = length(spherePos - pos);

	if(d < radius){

		if(args.uniforms.brushColorMode == BRUSHCOLORMODE_NORMAL){
			float w_dist = clamp((radius - d) / radius, 0.0f, 1.0f);
			float w_opacity = paintColor.a;
			float w = w_dist * w_opacity;

			float splatOpacity = stashedColors[index].normalized().a;
			// Current color, modified by previous brush steps
			vec3 original = stashedColors[index].normalized();
			vec3 current = model.color[index].normalized();
			vec3 newCurrent = (1.0f - w) * current + w * vec3{paintColor};
			vec3 target = (1.0f - w) * original + w * vec3{paintColor};
			vec3 max = (1.0f - w_opacity) * original + w_opacity * vec3{paintColor};

			vec3 dir = normalize(target - original);
			float u_target = dot(dir, target - original);
			float u_current = dot(dir, current - original);
			float u_newCurrent = dot(dir, newCurrent - original);
			float u_max = dot(dir, max - original);

			if(u_newCurrent > u_max){
				model.color[index] = Color::fromNormalized(vec4{max, splatOpacity});
			}else{
				model.color[index] = Color::fromNormalized(vec4{newCurrent, splatOpacity});
			}
		}else if(args.uniforms.brushColorMode == BRUSHCOLORMODE_HUE_SATURATION){
			float splatOpacity = stashedColors[index].normalized().a;
			vec3 csplat = model.color[index].normalized();

			vec3 hsl_brush = rgbToHSL(paintColor.r, paintColor.g, paintColor.b);
			vec3 hsl_splat = rgbToHSL(csplat.r, csplat.g, csplat.b);
			
			hsl_splat.r = hsl_brush.r;
			hsl_splat.g = hsl_brush.g;
			vec3 result = hslToRgb(hsl_splat.r, hsl_splat.g, hsl_splat.b);

			model.color[index] = Color::fromNormalized(vec4{result, splatOpacity});
		}

	}
}

extern "C" __global__
void kernel_swap_colors(
	Color* a,
	Color* b,
	uint32_t numSplats
){
	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int index = grid.thread_rank();

	if(index >= numSplats) return;

	Color tmp = a[index];
	a[index] = b[index];
	b[index] = tmp;
}

extern "C" __global__
void kernel_countChangedColors(
	Color* original,
	Color* modified,
	uint32_t numSplats,
	uint32_t* counter
){
	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int index = grid.thread_rank();

	if(index >= numSplats) return;

	Color a = original[index];
	Color b = modified[index];
	bool isDifferent = a.r != b.r || a.g != b.g || a.b != b.b || a.a != b.a;
	
	if(isDifferent){
		atomicAdd(counter, 1);
	}
}


extern "C" __global__
void kernel_create_color_diff(
	Color* original,
	Color* modified,
	uint32_t numSplats,
	uint32_t* diff_indices,
	Color* diff_colors,
	uint32_t* counter
){
	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int index = grid.thread_rank();

	if(index >= numSplats) return;

	Color a = original[index];
	Color b = modified[index];
	bool isDifferent = a.r != b.r || a.g != b.g || a.b != b.b || a.a != b.a;
	
	if(isDifferent){
		uint32_t targetIndex = atomicAdd(counter, 1);

		diff_indices[targetIndex] = index;
		diff_colors[targetIndex] = a;
	}
}

extern "C" __global__
void kernel_color_diff_swap(
	uint32_t* diff_indices,
	Color* diff_colors,
	Color* colors,
	uint32_t numDiffs
){
	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int index = grid.thread_rank();
	if(index >= numDiffs) return;

	uint32_t splatIndex = diff_indices[index];

	Color tmp = colors[splatIndex];
	colors[splatIndex] = diff_colors[index];
	diff_colors[index] = tmp;
}


extern "C" __global__
void kernel_setup_splatmask(
	GaussianData model,
	uint32_t* splatmask
){
	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int splatIndex = grid.thread_rank();

	if(splatIndex >= model.count) return;

	uint32_t flags = model.flags[splatIndex];
	bool isSelected = flags & FLAGS_SELECTED;

	if(isSelected){
		uint32_t maskIndex = splatIndex / 32;
		uint32_t bitIndex = splatIndex % 32;
		uint32_t mask = 1 << bitIndex;

		atomicOr(&splatmask[maskIndex], mask);
	}
}

extern "C" __global__
void kernel_get_selectionmask(
	GaussianData model,
	uint32_t* mask
){
	auto grid = cg::this_grid();
	int splatIndex = grid.thread_rank();

	if(splatIndex >= model.count) return;

	uint32_t flags = model.flags[splatIndex];
	bool isSelected = flags & FLAGS_SELECTED;
	
	if(isSelected){
		setBit(mask, splatIndex);
	}else{
		clearBit(mask, splatIndex);
	}
}

// extern "C" __global__
// void kernel_invertBits(
// 	uint32_t* mask, uint32_t numU32
// ){
// 	auto grid = cg::this_grid();
// 	int index = grid.thread_rank();

// 	if(index >= numU32) return;

// 	mask[index] = ~mask[index];
// }

extern "C" __global__
void kernel_set_selection(
	GaussianData model,
	uint32_t* selectionMask,
	bool inverted
){

	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int splatIndex = grid.thread_rank();

	if(splatIndex >= model.count) return;

	uint32_t flags = model.flags[splatIndex];

	flags = flags & ~FLAGS_SELECTED;

	bool isSet = getBit(selectionMask, splatIndex);

	if(inverted){
		isSet = !isSet;
	}

	if(isSet){
		flags = flags | FLAGS_SELECTED;
	}

	model.flags[splatIndex] = flags;
}

extern "C" __global__
void kernel_select_masked(
	GaussianData model,
	uint32_t* selectionMask
){

	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int splatIndex = grid.thread_rank();

	if(splatIndex >= model.count) return;

	// uint32_t maskIndex = splatIndex / 32;
	// uint32_t bitIndex = splatIndex % 32;
	// uint32_t mask = 1 << bitIndex;

	// bool isSet = (selectionMask[maskIndex] & mask ) != 0;
	bool isSet = getBit(selectionMask, splatIndex);

	if(isSet){
		uint32_t flags = model.flags[splatIndex];

		flags = flags | FLAGS_SELECTED;

		model.flags[splatIndex] = flags;
	}
}

extern "C" __global__
void kernel_delete_masked(
	GaussianData model,
	uint32_t* selectionMask
){
	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int splatIndex = grid.thread_rank();

	if(splatIndex >= model.count) return;

	uint32_t maskIndex = splatIndex / 32;
	uint32_t bitIndex = splatIndex % 32;
	uint32_t mask = 1 << bitIndex;

	bool isSet = (selectionMask[maskIndex] & mask ) != 0;

	if(isSet){
		uint32_t flags = model.flags[splatIndex];

		flags = flags | FLAGS_DELETED;

		model.flags[splatIndex] = flags;
	}
}

extern "C" __global__
void kernel_deselect_masked(
	GaussianData model,
	uint32_t* selectionMask
){

	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int splatIndex = grid.thread_rank();

	if(splatIndex >= model.count) return;

	uint32_t maskIndex = splatIndex / 32;
	uint32_t bitIndex = splatIndex % 32;
	uint32_t mask = 1 << bitIndex;

	// bool isSet = (selectionMask[maskIndex] & mask ) != 0;

	bool isSet = getBit(selectionMask, splatIndex);

	if(isSet){
		uint32_t flags = model.flags[splatIndex];

		flags = flags & (~FLAGS_SELECTED);

		model.flags[splatIndex] = flags;
	}
}

extern "C" __global__
void kernel_undelete_masked(
	GaussianData model,
	uint32_t* selectionMask
){
	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	int splatIndex = grid.thread_rank();

	if(splatIndex >= model.count) return;

	uint32_t maskIndex = splatIndex / 32;
	uint32_t bitIndex = splatIndex % 32;
	uint32_t mask = 1 << bitIndex;

	bool isSet = (selectionMask[maskIndex] & mask ) != 0;

	if(isSet){
		uint32_t flags = model.flags[splatIndex];

		flags = flags & (~FLAGS_DELETED);

		model.flags[splatIndex] = flags;
	}
}

extern "C" __global__
void kernel_compute_boundingbox2(CommonLaunchArgs args, GaussianData model, Box3& box, bool onlySelected){

	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();
	
	int numSplatsPerThread = (model.count + grid.num_threads() - 1) / grid.num_threads();
	int numSplatsPerBlock = numSplatsPerThread * block.num_threads();

	int index = grid.thread_rank();

	vec3 w_min = {Infinity, Infinity, Infinity};
	vec3 w_max = {-Infinity, -Infinity, -Infinity};

	for(int i = 0; i < numSplatsPerThread; i++){

		int firstSplatOfBlock = grid.block_rank() * numSplatsPerBlock;

		int splatIndex = firstSplatOfBlock + i * block.num_threads() + block.thread_rank();

		if(splatIndex >= model.count) continue;

		bool deleted = model.flags[splatIndex] & FLAGS_DELETED;
		bool selected = model.flags[splatIndex] & FLAGS_SELECTED;

		if(deleted) continue;
		if(onlySelected && !selected) continue;

		vec3 pos = vec3(model.transform * vec4(model.position[splatIndex], 1.0f));

		w_min.x = min(w_min.x, pos.x);
		w_min.y = min(w_min.y, pos.y);
		w_min.z = min(w_min.z, pos.z);
		w_max.x = max(w_max.x, pos.x);
		w_max.y = max(w_max.y, pos.y);
		w_max.z = max(w_max.z, pos.z);
	}

	atomicMinFloat(&box.min.x, w_min.x);
	atomicMinFloat(&box.min.y, w_min.y);
	atomicMinFloat(&box.min.z, w_min.z);
	atomicMaxFloat(&box.max.x, w_max.x);
	atomicMaxFloat(&box.max.y, w_max.y);
	atomicMaxFloat(&box.max.z, w_max.z);
}

extern "C" __global__
void kernel_compute_boundingbox(CommonLaunchArgs args, GaussianData model, vec3& min, vec3& max){

	auto block = cg::this_thread_block();

	int index = cg::this_grid().thread_rank();

	vec3 pos = {0, 0, 0};

	bool deleted = model.flags[index] & FLAGS_DELETED;

	if(index < model.count && !deleted){
		pos = vec3(model.transform * vec4(model.position[index], 1.0f));
	};

	int lane = threadIdx.x % warpSize;

	float warpMinX = warpReduceMin(pos.x);
	float warpMinY = warpReduceMin(pos.y);
	float warpMinZ = warpReduceMin(pos.z);

	float warpMaxX = warpReduceMax(pos.x);
	float warpMaxY = warpReduceMax(pos.y);
	float warpMaxZ = warpReduceMax(pos.z);

	if(index == 0){
		min.x = 0.0f;
		min.y = 0.0f;
		min.z = 0.0f;
	}

	float blockMaxX = blockReduceMax(pos.x);
	float blockMaxY = blockReduceMax(pos.y);
	float blockMaxZ = blockReduceMax(pos.z);

	if(block.thread_rank() == 0){
		atomicMaxFloat(&max.x, blockMaxX);
		atomicMaxFloat(&max.y, blockMaxY);
		atomicMaxFloat(&max.z, blockMaxZ);
	}
}



// Bubble sort!
// More specififically odd-even sort, see https://en.wikipedia.org/wiki/Odd%E2%80%93even_sort
// But it's basically parallel bubble-sort, and it's nice being able to claim you're using bubble sort for real.
void bubbleSort(uint64_t* list, int count){

	auto block = cg::this_thread_block();

	auto swap = [&](int i, int j){
		uint64_t tmp = list[i];
		list[i] = list[j];
		list[j] = tmp;
	};

	__shared__ bool sh_sorted;
	sh_sorted = false;

	block.sync();

	int safeguard = 0;
	while(true){

		sh_sorted = true;

		block.sync();

		// sort odd-even pairs [1, 2] [3, 4], ...
		for(
			int i = 2 * block.thread_rank() + 1;
			i < count - 1;
			i += block.num_threads()
		){

			if(list[i] > list[i + 1]){
				swap(i, i + 1);
				sh_sorted = false;
			}
		}

		block.sync();

		// sort even-odd pairs [0, 1], [2, 3] ...
		for(
			int i = 2 * block.thread_rank() + 0;
			i < count - 1;
			i += block.num_threads()
		){

			if(list[i] > list[i + 1]){
				swap(i, i + 1);
				sh_sorted = false;
			}
		}

		block.sync();

		if(sh_sorted) break;

		safeguard++;
		if(safeguard > 1000){
			printf("exceeded safeguard: %u, ... count: %u \n", safeguard, count);

			return;
		}
	}

}

extern "C" __global__
void kernel_computeHoveredObject(CommonLaunchArgs args, RenderTarget target){

	auto grid = cg::this_grid();
	if(grid.thread_rank() > 0) return;

	int px = clamp(args.mouseEvents.pos_x, 0.0f, target.width - 1.0f);
	int py = clamp(args.mouseEvents.pos_y, 0.0f, target.height - 1.0f);
	int pixelID = px + target.width * py;

	uint64_t pixel = target.framebuffer[pixelID];
	uint32_t framebufferDepthBits = pixel >> 32;
	float depth = target.measurementDepth
		? target.measurementDepth[pixelID]
		: __int_as_float(framebufferDepthBits);

	// Non-Gaussian geometry does not write measurementDepth, so retain the
	// existing framebuffer depth as a fallback for those pixels.
	if(__float_as_uint(depth) == Infinity){
		depth = __int_as_float(framebufferDepthBits);
	}

	uint32_t colorBits = uint32_t(pixel);
	uint8_t* rgba = (uint8_t*)&colorBits;
	args.state->hovered_color = {rgba[0], rgba[1], rgba[2], rgba[3]};

	// A point reconstructed on the inverted shell is not a source-scene hit.
	if(args.uniforms.splatRenderer == SPLATRENDERER_INVERSPHERE ||
	   __float_as_uint(depth) == Infinity || !(depth > 0.0f)){
		// CUDA defines Infinity as bits. Desktop tools compare against IEEE +infinity.
		args.state->hovered_depth = __int_as_float(Infinity);
		args.state->hovered_pos = {0.0f, 0.0f, 0.0f};
		return;
	}

	args.state->hovered_depth = depth;

	// Reconstruct the selected position from the center pixel and its depth.
	vec4 i_viewpos = {
		((2.0f * float(px) / target.width - 1.0f) * depth) / target.proj[0][0],
		((2.0f * float(py) / target.height - 1.0f) * depth) / target.proj[1][1],
		-depth,
		1.0f
	};
	vec4 i_worldpos = glm::inverse(target.view) * i_viewpos;
	args.state->hovered_pos = vec3(i_worldpos);
}


extern "C" __global__
void kernel_compute_mortoncodes_2x32bit(GaussianData splats, Box3 aabb, uint32_t* mortoncodes_lower, uint32_t* mortoncodes_higher, uint32_t* ordering){

	auto grid = cg::this_grid();
	uint32_t index = grid.thread_rank();

	if(index >= splats.count) return;
	

	// from: https://www.forceflow.be/2013/10/07/morton-encodingdecoding-through-bit-interleaving-implementations/
	// license: Creative Commons Attribute-NonCommercial Sharealike 3.0 Unported license.
	// also: https://github.com/Forceflow/libmorton

	// method to seperate bits from a given integer 3 positions apart
	auto splitBy3 = [](uint32_t a) -> uint64_t {
		uint64_t x = a & 0x1fffff; // we only look at the first 21 bits
		
		x = (x | x << 32) & 0x1f00000000ffff; // shift left 32 bits, OR with self, and 00011111000000000000000000000000000000001111111111111111
		x = (x | x << 16) & 0x1f0000ff0000ff; // shift left 32 bits, OR with self, and 00011111000000000000000011111111000000000000000011111111
		x = (x | x << 8) & 0x100f00f00f00f00f; // shift left 32 bits, OR with self, and 0001000000001111000000001111000000001111000000001111000000000000
		x = (x | x << 4) & 0x10c30c30c30c30c3; // shift left 32 bits, OR with self, and 0001000011000011000011000011000011000011000011000011000100000000
		x = (x | x << 2) & 0x1249249249249249;
		
		return x;
	};

	auto encode = [&splitBy3](uint32_t x, uint32_t y, uint32_t z) -> uint64_t {
		uint64_t answer = 0;
		answer |= (splitBy3(x) << 2) | (splitBy3(y) << 1) | (splitBy3(z) << 0);
		
		return answer;
	};

	vec3 size = aabb.max - aabb.min;
	float maxsize = max(max(size.x, size.y), size.z);

	float factor = 1'048'576.0f; // 2^20

	vec3 position = splats.position[index];
	uvec3 upos = ((position - aabb.min) / maxsize) * factor;

	// if(index == 0){
	// 	printf("splats.count: %d \n", splats.count);
	// 	printf("%.1f, %.1f, %.1f \n", aabb.min.x, aabb.min.y, aabb.min.z);
	// }

	uint64_t mortoncode = encode(upos.x, upos.y, upos.z);

	mortoncodes_lower[index] = mortoncode & 0xffffffff;
	mortoncodes_higher[index] = (mortoncode >> 32) & 0xffffffff;

	// mortoncodes[index] = mortoncode;
	ordering[index] = index;
}

extern "C" __global__
void kernel_compute_mortoncodes_32bit(GaussianData splats, Box3 aabb, uint32_t* mortoncodes, uint32_t* ordering){

	auto grid = cg::this_grid();
	uint32_t index = grid.thread_rank();

	if(index >= splats.count) return;
	

	// from: https://www.forceflow.be/2013/10/07/morton-encodingdecoding-through-bit-interleaving-implementations/
	// license: Creative Commons Attribute-NonCommercial Sharealike 3.0 Unported license.
	// also: https://github.com/Forceflow/libmorton

	// method to seperate bits from a given integer 3 positions apart
	auto splitBy3 = [](uint32_t a) -> uint64_t {
		uint64_t x = a & 0x1fffff; // we only look at the first 21 bits
		
		x = (x | x << 32) & 0x001f00000000ffff; // shift left 32 bits, OR with self, and 00011111000000000000000000000000000000001111111111111111
		x = (x | x << 16) & 0x001f0000ff0000ff; // shift left 32 bits, OR with self, and 00011111000000000000000011111111000000000000000011111111
		x = (x | x <<  8) & 0x100f00f00f00f00f; // shift left 32 bits, OR with self, and 0001000000001111000000001111000000001111000000001111000000000000
		x = (x | x <<  4) & 0x10c30c30c30c30c3; // shift left 32 bits, OR with self, and 0001000011000011000011000011000011000011000011000011000100000000
		x = (x | x <<  2) & 0x1249249249249249;
		
		return x;
	};

	auto encode = [&splitBy3](uint32_t x, uint32_t y, uint32_t z) -> uint64_t {
		uint64_t answer = 0;
		answer |= (splitBy3(x) << 2) | (splitBy3(y) << 1) | (splitBy3(z) << 0);
		
		return answer;
	};

	vec3 size = aabb.max - aabb.min;
	float maxsize = max(max(size.x, size.y), size.z);

	float factor = 1024.0f;

	vec3 position = splats.transform * vec4(splats.position[index], 1.0f);
	uvec3 upos = ((position - aabb.min) / maxsize) * factor;

	// if(index == 0){
	// 	printf("splats.count: %d \n", splats.count);
	// 	printf("%.1f, %.1f, %.1f \n", aabb.min.x, aabb.min.y, aabb.min.z);
	// }

	uint64_t mortoncode = encode(upos.x, upos.y, upos.z);

	// mortoncode = (mortoncode >> 18) << 18;
	// mortoncode = mortoncode << 18;

	// if(length(splats.scale[index]) > 30.0f){
	// 	// // mortoncode = mortoncode | (1 << 62);
	// 	// mortoncode = 0;
	// }

	// mortoncodes_lower[index] = mortoncode & 0xffffffff;
	// mortoncodes_higher[index] = (mortoncode >> 32) & 0xffffffff;

	mortoncodes[index] = mortoncode;
	ordering[index] = index;
}

// set deletionlist[splatIndex] to 0xffffffff if splat is flagged for removal
extern "C" __global__
void kernel_compute_deletionlist(GaussianData splats, uint32_t* deletionlist){

	auto grid = cg::this_grid();
	uint32_t index = grid.thread_rank();

	if(index >= splats.count) return;

	if(splats.flags[index] & FLAGS_DELETED){
		deletionlist[index] = 0xffffffff;
	}
}

extern "C" __global__
void kernel_downsample(GaussianData source, GaussianData target, void* ptr_sampleGrid, uint32_t* counter){

	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	uint32_t sourceIndex = grid.thread_rank();

	int sampleGridSize = 256;
	float fSampleGridSize = sampleGridSize;

	vec3 aabbSize = source.max - source.min;
	vec3 gridMin = source.min;
	float gridSize = max(max(aabbSize.x, aabbSize.y), aabbSize.z);

	struct RGBA{
		float r, g, b, a;
	};

	auto toCellID = [&](int X, int Y, int Z){
		uint32_t cellID = X + Y * sampleGridSize + Z * sampleGridSize * sampleGridSize;
		cellID = clamp(cellID, 0u, sampleGridSize * sampleGridSize * sampleGridSize - 1u);

		return cellID;
	};

	auto toCellCoord = [&](int cellID){
		int Z = cellID / (sampleGridSize * sampleGridSize);
		int Y = (cellID % (sampleGridSize * sampleGridSize)) / sampleGridSize;
		int X = cellID % sampleGridSize;

		return ivec3(X, Y, Z);
	};

	RGBA* sampleGrid = (RGBA*)ptr_sampleGrid;
	float* sampleGridf = (float*)ptr_sampleGrid;
	uint32_t* sampleGrid_u = (uint32_t*)ptr_sampleGrid;

	// // CLEAR SAMPLE GRID
	// process(4 * sampleGridSize * sampleGridSize * sampleGridSize, [&](int index){
	// 	sampleGridf[index] = 0.0f;
	// });
	
	// grid.sync();

	// // sample splats
	// process(source.count, [&](int index){

	// 	vec3 pos = source.transform * vec4(source.position[index], 1.0f);
	// 	vec4 color = source.color[index];
	// 	// uint16_t* rgba = (uint16_t*)&color;
	// 	vec3 scale = source.scale[index];

	// 	vec3 samplePos = fSampleGridSize * (pos - source.min) / gridSize;
	// 	ivec3 sampleCoord = (ivec3)samplePos;

	// 	uint32_t cellIndex = toCellID(sampleCoord.x, sampleCoord.y, sampleCoord.z);

	// 	float w_scale = clamp(scale.x * scale.y * scale.z * 100'000.0f, 0.001f, 100.0f);
	// 	uint32_t weight = 255.0f * float(rgba[3]) * w_scale;

	// 	atomicAdd(&sampleGrid_u[4 * cellIndex + 0], weight * uint32_t(rgba[0]));
	// 	atomicAdd(&sampleGrid_u[4 * cellIndex + 1], weight * uint32_t(rgba[1]));
	// 	atomicAdd(&sampleGrid_u[4 * cellIndex + 2], weight * uint32_t(rgba[2]));
	// 	atomicAdd(&sampleGrid_u[4 * cellIndex + 3], weight);
	// });

	// grid.sync();

	// // EXTRACT SPLATS FROM SAMPLE GRID
	// process(sampleGridSize * sampleGridSize * sampleGridSize, [&](int cellIndex){
	// 	uint32_t R = sampleGrid_u[4 * cellIndex + 0];
	// 	uint32_t G = sampleGrid_u[4 * cellIndex + 1];
	// 	uint32_t B = sampleGrid_u[4 * cellIndex + 2];
	// 	uint32_t A = sampleGrid_u[4 * cellIndex + 3];

	// 	if(A > 100){
	// 		uint32_t targetIndex = atomicAdd(counter, 1);

	// 		if(targetIndex < 1'000'000){

	// 			uint64_t color;
	// 			uint16_t* rgba = (uint16_t*)&color;
	// 			rgba[0] = R / A;
	// 			rgba[1] = G / A;
	// 			rgba[2] = B / A;
	// 			rgba[3] = 65535;

	// 			ivec3 cellCoord = toCellCoord(cellIndex);
	// 			vec3 pos = gridSize * vec3(cellCoord) / fSampleGridSize + source.min;

	// 			target.position[targetIndex]   = pos;
	// 			target.scale[targetIndex]      = vec3{1.0f, 1.0f, 1.0f} * 0.005f * 2.0f;
	// 			target.quaternion[targetIndex] = {1.0f, 0.0f, 0.0f, 0.0f};
	// 			target.color[targetIndex]      = color;
	// 		}
	// 	}
	// });



}

// Filters splats in source and writes those that pass in target.
// - If target.position is nullptr, it just counts without storing splats
// - Splats are stored at splats[atomicAdd(counter, 1)].
//   This means that if the target already has n splats, then the counter must be initialized to n.
extern "C" __global__
void kernel_filter(
	GaussianData source, 
	GaussianData target, 
	FilterRules rules, 
	uint32_t* counter
){

	auto grid = cg::this_grid();
	auto block = cg::this_thread_block();

	process(source.count, [&](int sourceIndex){

		vec3 pos            = source.position[sourceIndex];
		vec3 scale          = source.scale[sourceIndex];
		vec4 quaternion     = source.quaternion[sourceIndex];
		Color color         = source.color[sourceIndex];
		uint32_t flags      = source.flags[sourceIndex];

		bool isSelected = flags & FLAGS_SELECTED;
		bool isDeleted = flags & FLAGS_DELETED;

		bool acceptSplat = true;

		if(rules.selection == FILTER_SELECTION_SELECTED){
			acceptSplat = acceptSplat && isSelected;
		}else if(rules.selection == FILTER_SELECTION_UNSELECTED){
			acceptSplat = acceptSplat && !isSelected;
		}

		if(rules.deleted == FILTER_DELETED_NONDELETED){
			acceptSplat = acceptSplat && !isDeleted;
		}else if(rules.deleted == FILTER_DELETED_DELETED){
			acceptSplat = acceptSplat && isDeleted;
		}

		if(acceptSplat){
			uint32_t targetIndex = atomicAdd(counter, 1);

			// if position is null, we just count but don't copy splats.
			if(target.position){
				target.position[targetIndex]   = pos;
				target.scale[targetIndex]      = scale;
				target.quaternion[targetIndex] = quaternion;
				target.color[targetIndex]      = color;
				target.flags[targetIndex]      = flags;
				if (target.shDegree > 0) target.color_resolved[targetIndex] = 0;
				// Compaction reorders rows. Keep each Gaussian's SH data with its other attributes.
				for (int c = 0; c < target.numSHCoefficients; ++c) {
					target.sphericalHarmonics[size_t(targetIndex) * target.numSHCoefficients + c] =
						c < source.numSHCoefficients ? source.sphericalHarmonics[size_t(sourceIndex) * source.numSHCoefficients + c] : 0.f;
				}
			}
		}

	});
}

extern "C" __global__
void kernel_memset_u64(uint64_t* data, uint64_t value, uint64_t count){
	uint64_t index = cg::this_grid().thread_rank();

	if(index >= count) return;
	
	data[index] = value;
}
