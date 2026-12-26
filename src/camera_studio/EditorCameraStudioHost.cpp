#include "EditorCameraStudioHost.h"
#include "../SplatEditor.h"
#include "tsog/TsogSceneNode.h"
#include "cudaGL.h"

#include <array>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
void checkCuda(CUresult result, const char* operation) {
	if(result == CUDA_SUCCESS) return;
	const char* message = nullptr;
	cuGetErrorString(result, &message);
	throw std::runtime_error(std::string(operation) + ": " + (message ? message : "CUDA error"));
}

// 保存调用方的 GL 状态，预览不再假设自己总在主窗口绘制前执行。
struct GlStateScope {
	GLint drawFramebuffer = 0, readFramebuffer = 0, packBuffer = 0;
	std::array<GLint, 4> viewport{};
	static constexpr std::array<GLenum, 8> packNames{
		GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_IMAGE_HEIGHT,
		GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_IMAGES,
		GL_PACK_SWAP_BYTES, GL_PACK_LSB_FIRST};
	std::array<GLint, packNames.size()> packValues{};
	GlStateScope() {
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
		glGetIntegerv(GL_VIEWPORT, viewport.data());
		glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
		for(size_t i = 0; i < packNames.size(); ++i) glGetIntegerv(packNames[i], &packValues[i]);
	}
	void prepareReadback() const {
		glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
		for(auto name : packNames) glPixelStorei(name, name == GL_PACK_ALIGNMENT ? 1 : 0);
	}
	~GlStateScope() {
		for(size_t i = 0; i < packNames.size(); ++i) glPixelStorei(packNames[i], packValues[i]);
		glBindBuffer(GL_PIXEL_PACK_BUFFER, GLuint(packBuffer));
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(drawFramebuffer));
		glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(readFramebuffer));
		glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
	}
};

// 现有 draw 仍使用编辑器级状态；将兼容处理集中在宿主桥接层。
struct RenderStateScope {
	SplatEditor& editor;
	CommonLaunchArgs args;
	CUdeviceptr lines, hostLines;
	bool soa, bandwidth, intersections, hostTimings, kernelTimings;
	std::vector<TriangleQueueItem> triangles;
	int64_t splats, fragments, renderedTriangles;
	int tileFragments;
	std::vector<std::pair<std::string, std::string>> debugValues;
	explicit RenderStateScope(SplatEditor& value)
		: editor(value), args(value.launchArgs), lines(value.cptr_numLines),
		hostLines(value.cptr_numLines_host), soa(value.settings.renderSoA),
		bandwidth(value.settings.renderBandwidth), intersections(value.settings.renderFragIntersections),
		hostTimings(Runtime::measureTimings), kernelTimings(CudaModularProgram::measureTimings),
		triangles(std::move(value.triangleQueue)), splats(Runtime::numVisibleSplats),
		fragments(Runtime::numVisibleFragments), renderedTriangles(Runtime::numRenderedTriangles),
		tileFragments(Runtime::totalTileFragmentCount), debugValues(std::move(Runtime::debugValueList)) {
		value.triangleQueue.clear();
		Runtime::debugValueList.clear();
		value.settings.renderSoA = value.settings.renderBandwidth = value.settings.renderFragIntersections = false;
		// 主视图尚未解析的 CUDA 计时记录保持原样，预览不向其中追加。
		Runtime::measureTimings = CudaModularProgram::measureTimings = false;
		value.launchArgs.uniforms.measure = false;
	}
	~RenderStateScope() {
		editor.launchArgs = args;
		editor.cptr_numLines = lines; editor.cptr_numLines_host = hostLines;
		editor.settings.renderSoA = soa; editor.settings.renderBandwidth = bandwidth;
		editor.settings.renderFragIntersections = intersections;
		editor.triangleQueue = std::move(triangles);
		Runtime::numVisibleSplats = splats; Runtime::numVisibleFragments = fragments;
		Runtime::numRenderedTriangles = renderedTriangles; Runtime::totalTileFragmentCount = tileFragments;
		Runtime::debugValueList = std::move(debugValues);
		Runtime::measureTimings = hostTimings; CudaModularProgram::measureTimings = kernelTimings;
	}
};

struct SurfaceMapping {
	CUgraphicsResource resource = nullptr;
	CUstream stream = nullptr;
	CUsurfObject surface = 0;
	bool mapped = false;
	void map() {
		checkCuda(cuGraphicsMapResources(1, &resource, stream), "Map preview texture");
		mapped = true;
		CUDA_RESOURCE_DESC description{};
		description.resType = CU_RESOURCE_TYPE_ARRAY;
		checkCuda(cuGraphicsSubResourceGetMappedArray(&description.res.array.hArray, resource, 0, 0),
			"Read preview texture array");
		checkCuda(cuSurfObjectCreate(&surface, &description), "Create preview surface");
	}
	void finish() {
		checkCuda(cuStreamSynchronize(stream), "Finish preview texture copy");
		if(surface) {
			checkCuda(cuSurfObjectDestroy(surface), "Destroy preview surface");
			surface = 0;
		}
		if(mapped) {
			checkCuda(cuGraphicsUnmapResources(1, &resource, stream), "Unmap preview texture");
			mapped = false;
		}
		checkCuda(cuStreamSynchronize(stream), "Release preview texture to OpenGL");
	}
	~SurfaceMapping() {
		if(!surface && !mapped) return;
		cuStreamSynchronize(stream);
		if(surface) cuSurfObjectDestroy(surface);
		if(mapped) cuGraphicsUnmapResources(1, &resource, stream);
		cuStreamSynchronize(stream);
	}
};
}

struct EditorCameraStudioHost::Impl {
	SplatEditor& editor;
	OrbitControls overviewControls;
	double overviewFovy = 47.136211;
	bool overviewSaved = false;
	std::shared_ptr<Framebuffer> framebuffer;
	std::shared_ptr<CudaVirtualMemory> pixels;
	CUdeviceptr state = 0, emptyLineCount = 0;
	CUgraphicsResource registeredTexture = nullptr;
	explicit Impl(SplatEditor& value) : editor(value) {}

	void ensurePreview(int width, int height) {
		if(!framebuffer) framebuffer = GLRenderer::createFramebuffer(width, height);
		if(framebuffer->width != width || framebuffer->height != height) {
			// GLTexture::setSize 会删除旧纹理，必须先取消 CUDA 注册。
			if(registeredTexture) {
				checkCuda(cuGraphicsUnregisterResource(registeredTexture), "Unregister resized preview texture");
				registeredTexture = nullptr;
			}
			framebuffer->setSize(width, height);
		}
		if(!pixels) pixels = CURuntime::allocVirtual("camera studio pixels");
		pixels->commit(uint64_t(width) * height * 8);
		if(!state) state = CURuntime::alloc("camera studio state", sizeof(DeviceState));
		if(!emptyLineCount) emptyLineCount = CURuntime::alloc("camera studio empty lines", 8);
		checkCuda(cuMemsetD8(emptyLineCount, 0, 8), "Clear preview line count");
		if(!registeredTexture) {
			// 私有注册不进入 SplatEditor::mapCudaGl 的进程级缓存。
			checkCuda(cuGraphicsGLRegisterImage(&registeredTexture, framebuffer->colorAttachments[0]->handle,
				GL_TEXTURE_2D, CU_GRAPHICS_REGISTER_FLAGS_WRITE_DISCARD | CU_GRAPHICS_REGISTER_FLAGS_SURFACE_LDST),
				"Register preview texture");
		}
	}

	void releasePreview() {
		if(!framebuffer && !pixels && !state && !emptyLineCount && !registeredTexture) return;
		cuCtxSynchronize();
		if(registeredTexture) {
			cuGraphicsUnregisterResource(registeredTexture);
			registeredTexture = nullptr;
		}
		if(state) { CURuntime::free(state); state = 0; }
		if(emptyLineCount) { CURuntime::free(emptyLineCount); emptyLineCount = 0; }
		if(pixels) { CURuntime::free(pixels); pixels.reset(); }
		// 现有 Framebuffer/GLTexture 类型没有释放 GL 句柄的析构函数。
		if(framebuffer) {
			for(const auto& attachment : framebuffer->colorAttachments) glDeleteTextures(1, &attachment->handle);
			if(framebuffer->depth) glDeleteTextures(1, &framebuffer->depth->handle);
			glDeleteFramebuffers(1, &framebuffer->handle);
			framebuffer.reset();
		}
	}
};

EditorCameraStudioHost::EditorCameraStudioHost(SplatEditor& editor) : impl(std::make_unique<Impl>(editor)) {}
EditorCameraStudioHost::~EditorCameraStudioHost() { shutdown(); }

CameraKeyframe EditorCameraStudioHost::camera() const {
	CameraKeyframe key;
	key.position = glm::vec3(GLRenderer::camera->world[3]);
	key.orientation = cameraNormalizeQuaternion(glm::quat_cast(glm::mat3(GLRenderer::camera->world)));
	key.fovy = float(GLRenderer::camera->fovy);
	return key;
}

void EditorCameraStudioHost::applyCamera(const CameraKeyframe& key) {
	auto& camera = *GLRenderer::camera;
	camera.world = key.world(); camera.position = key.position; camera.fovy = key.fovy;
	camera.update();
}

CameraStudioViewport EditorCameraStudioHost::viewport() const {
	return {glm::mat4(GLRenderer::camera->view), glm::mat4(GLRenderer::camera->proj),
		glm::vec2(float(GLRenderer::width), float(GLRenderer::height))};
}

CameraStudioInput EditorCameraStudioHost::input() const {
	auto down = [](int key) { return glfwGetKey(GLRenderer::window, key) == GLFW_PRESS ? 1.0f : 0.0f; };
	return {GLRenderer::timeSinceLastFrame,
		glm::vec3(down(GLFW_KEY_D) - down(GLFW_KEY_A), down(GLFW_KEY_E) - down(GLFW_KEY_Q), down(GLFW_KEY_S) - down(GLFW_KEY_W)),
		Runtime::getKeyAction('t') == GLFW_PRESS, Runtime::getKeyAction('r') == GLFW_PRESS,
		Runtime::getKeyAction(GLFW_KEY_DELETE) == GLFW_PRESS};
}

glm::vec3 EditorCameraStudioHost::overviewTarget() const { return glm::vec3(Runtime::controls->target); }
float EditorCameraStudioHost::overviewRadius() const { return float(Runtime::controls->radius); }

void EditorCameraStudioHost::captureOverview() {
	if(impl->overviewSaved) return;
	impl->overviewControls = *Runtime::controls;
	impl->overviewFovy = GLRenderer::camera->fovy;
	impl->overviewSaved = true;
}

void EditorCameraStudioHost::restoreOverview() {
	if(!impl->overviewSaved) return;
	*Runtime::controls = impl->overviewControls;
	Runtime::controls->isLeftDown = Runtime::controls->isRightDown = false;
	Runtime::controls->mousePos = {Runtime::mouseEvents.pos_x, Runtime::mouseEvents.pos_y};
	Runtime::controls->update();
	GLRenderer::camera->world = Runtime::controls->world;
	GLRenderer::camera->position = glm::dvec3(GLRenderer::camera->world[3]);
	GLRenderer::camera->fovy = impl->overviewFovy;
	GLRenderer::camera->update();
	impl->overviewSaved = false;
}

void EditorCameraStudioHost::consumeMouse() {
	Runtime::controls->isLeftDown = Runtime::controls->isRightDown = Runtime::controls->isMiddleDown = false;
	Runtime::controls->mousePos = {Runtime::mouseEvents.pos_x, Runtime::mouseEvents.pos_y};
}

void EditorCameraStudioHost::prepareStudio() {
	cancelAction();
	impl->editor.settings.multiView = false;
	impl->editor.settings.enableStereoFramebufferTest = false;
}

CameraStudioAvailability EditorCameraStudioHost::availability() const {
	const auto& editor = impl->editor;
	return {!editor.ovr->isActive(), !editor.settings.hideGUI,
		!editor.settings.multiView && !editor.settings.enableStereoFramebufferTest,
		bool(editor.state.currentAction)};
}

void EditorCameraStudioHost::disableShortcuts() { impl->editor.temporarilyDisableShortcuts(); }
void EditorCameraStudioHost::cancelAction() { impl->editor.setAction(nullptr); }

std::vector<glm::vec3> EditorCameraStudioHost::sampleScenePoints() {
	std::vector<glm::vec3> points;
	struct Source {
		glm::mat4 world;
		size_t count;
		const glm::vec3* positions;
		const uint32_t* flags;
	};
	std::vector<Source> sources;
	auto& scene = impl->editor.scene;
	forEachRenderableSplat(scene, [&](SNSplats* node) {
		const auto& data = node->dmng.data;
		if(node->visible && !node->hidden && data.count)
			sources.push_back({node->transform_global, size_t(data.count), data.position, data.flags});
	});
	scene.process<SNPoints>([&](SNPoints* node) {
		const auto& data = node->manager.data;
		if(node->visible && !node->hidden && data.count)
			sources.push_back({node->transform_global, size_t(data.count), data.position, data.flags});
	});
	scene.process<SNTriangles>([&](SNTriangles* node) {
		if(node->visible && !node->hidden && node->data.count)
			sources.push_back({node->transform_global, size_t(node->data.count) * 3, node->data.position, nullptr});
	});
	if(sources.empty()) return points;
	checkCuda(cuCtxSynchronize(), "Prepare camera map sampling");
	for(const auto& source : sources) {
		size_t count = std::min(source.count, std::max<size_t>(1, 12000 / sources.size()));
		size_t stride = source.count / count;
		std::vector<glm::vec3> positions(count);
		std::vector<uint32_t> flags(count);
		CUDA_MEMCPY2D copy{};
		copy.srcMemoryType = CU_MEMORYTYPE_DEVICE; copy.dstMemoryType = CU_MEMORYTYPE_HOST;
		copy.srcDevice = (CUdeviceptr)source.positions; copy.srcPitch = stride * sizeof(glm::vec3);
		copy.dstHost = positions.data(); copy.dstPitch = sizeof(glm::vec3);
		copy.WidthInBytes = sizeof(glm::vec3); copy.Height = count;
		if(cuMemcpy2D(&copy) != CUDA_SUCCESS) continue;
		if(source.flags) {
			copy.srcDevice = (CUdeviceptr)source.flags; copy.srcPitch = stride * sizeof(uint32_t);
			copy.dstHost = flags.data(); copy.dstPitch = sizeof(uint32_t); copy.WidthInBytes = sizeof(uint32_t);
			if(cuMemcpy2D(&copy) != CUDA_SUCCESS) continue;
		}
		for(size_t i = 0; i < count; ++i) {
			auto point = glm::vec3(source.world * glm::vec4(positions[i], 1));
			if(!(flags[i] & FLAGS_DELETED) && std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z))
				points.push_back(point);
		}
	}
	return points;
}

CameraPreviewFrame EditorCameraStudioHost::renderPreview(const CameraPreviewRequest& request) {
	return renderLayer(request,nullptr);
}

CameraPreviewFrame EditorCameraStudioHost::renderLayer(const CameraPreviewRequest& request,LayerReadback* data) {
	if(request.width < 16 || request.width > 4096 || request.height < 16 || request.height > 4096)
		throw std::runtime_error("Invalid camera preview dimensions.");
	auto& editor = impl->editor;
	GlStateScope glState;
	checkCuda(cuCtxSynchronize(), "Prepare camera preview");
	impl->ensurePreview(request.width, request.height);
	RenderStateScope renderState(editor);
	checkCuda(cuMemsetD8(impl->state, 0, sizeof(DeviceState)), "Clear camera preview state");
	editor.launchArgs.state = (DeviceState*)impl->state;
	editor.launchArgs.brush = {}; editor.launchArgs.rectselect = {};
	editor.launchArgs.mouseEvents = {};
	editor.launchArgs.mouseEvents.pos_x = editor.launchArgs.mouseEvents.pos_y = -1;
	editor.launchArgs.mouseEvents_prev = editor.launchArgs.mouseEvents;
	editor.launchArgs.keyEvents.numEvents = 0;
	editor.launchArgs.uniforms.camWorld = request.pose.world();
	editor.launchArgs.uniforms.inset.show = false;
	editor.launchArgs.uniforms.measurementDepthMode = 0;
	editor.cptr_numLines = editor.cptr_numLines_host = impl->emptyLineCount;
	RenderTarget target{};
	target.cameraPreview = true;
	target.width = request.width; target.height = request.height;
	target.framebuffer = (uint64_t*)impl->pixels->cptr;
	target.view = glm::inverse(request.pose.world());
	float nearPlane = float(GLRenderer::camera->near), farPlane = float(GLRenderer::camera->far);
	float aspect = float(request.width) / request.height, fov = glm::radians(request.pose.fovy);
	target.proj = Camera::createProjectionMatrix(nearPlane, fov, aspect);
	target.VP = Camera::createVP(nearPlane, farPlane, fov, aspect, request.width, request.height);
	// Only an isolated static layer can use a single local row namespace.
	const size_t pixels=size_t(request.width)*request.height;
	struct DeviceRows { CUdeviceptr ptr=0; ~DeviceRows(){ if(ptr) cuMemFree(ptr); } } ids;
	std::unique_ptr<Scene> isolated;
	if(data) {
		if (!data->layer || !data->layer->children.empty() || !data->layer->renderOverride.expired())
			throw std::runtime_error("Expected one source layer without children or preview overrides.");
		isolated=std::make_unique<Scene>();
		isolated->world->children.push_back(data->layer);
		checkCuda(cuMemAlloc(&ids.ptr,(pixels+data->layer->dmng.data.count)*sizeof(uint64_t)), "Allocate visibility buffer");
		target.indexbuffer=reinterpret_cast<uint64_t*>(ids.ptr);
		checkCuda(cuMemsetD8(ids.ptr,255,pixels*sizeof(uint64_t)), "Clear visibility buffer");
		editor.launchArgs.uniforms.measurementDepthMode=2;
		editor.launchArgs.uniforms.showRing=false;
		editor.launchArgs.uniforms.showTiles=false;
	}
	std::vector<RenderTarget> targets{target};
	editor.draw(isolated?isolated.get():&editor.scene, targets); target = targets[0];
	if(data) {
		data->view=target.view;
		data->projection=target.proj;
		std::vector<uint64_t> deviceRows(pixels);
		std::vector<float> depth(pixels);
		checkCuda(cuMemcpyDtoH(deviceRows.data(),ids.ptr,pixels*sizeof(uint64_t)),"Read visible IDs");
		checkCuda(cuMemcpyDtoH(depth.data(),CUdeviceptr(target.measurementDepth),pixels*sizeof(float)),"Read depth");
		data->rows.assign(pixels,UINT32_MAX);
		data->depth.assign(pixels,0);
		for(size_t i=0;i<pixels;++i) {
			const auto dst=(request.height-1-i/request.width)*request.width+i%request.width;
			if(deviceRows[i]<data->layer->dmng.data.count && std::isfinite(depth[i]) && depth[i]>0) {
				data->rows[dst]=uint32_t(deviceRows[i]);
				data->depth[dst]=depth[i];
			}
		}
	}
	SurfaceMapping mapping{impl->registeredTexture, editor.mainstream};
	mapping.map();
	editor.prog_gaussians_rendering->launch("kernel_toOpenGL",
		{&editor.launchArgs, &target, &mapping.surface}, request.width * request.height, editor.mainstream);
	mapping.finish();
	CameraPreviewFrame frame;
	frame.texture = impl->framebuffer->colorAttachments[0]->handle;
	if(request.readback) {
		std::vector<uint8_t> rgba(size_t(request.width) * request.height * 4);
		frame.rgb.resize(size_t(request.width) * request.height * 3);
		glState.prepareReadback();
		glGetTextureImage(GLuint(frame.texture), 0, GL_RGBA, GL_UNSIGNED_BYTE, GLsizei(rgba.size()), rgba.data());
		for(int y = 0; y < request.height; ++y) for(int x = 0; x < request.width; ++x) {
			size_t source = (size_t(request.height - 1 - y) * request.width + x) * 4;
			size_t destination = (size_t(y) * request.width + x) * 3;
			std::copy_n(rgba.data() + source, 3, frame.rgb.data() + destination);
		}
	}
	return frame;
}

void EditorCameraStudioHost::shutdown() {
	restoreOverview();
	impl->releasePreview();
}
