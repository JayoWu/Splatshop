
#include "GLRenderer.h"
#include "common.h"

#include "hybrid_scene/SceneImport.h"
#ifdef SPLATSHOP_ENABLE_AI_ASSISTANT
#include "ai_assistant/Assistant.h"
#endif
#ifdef SPLATSHOP_ENABLE_MCP
#include "mcp/EditorHost.h"
#endif
#include "editor/EditorRuntime.h"

#include "Runtime.h"
#include "CURuntime.h"
#include "ImageLoader.h"
#include "SplatEditor.h"

using namespace std;

SplatEditor* editor = nullptr;

void initCuda(){
	cuInit(0);

	CUcontext context;
	cuDeviceGet(&CURuntime::device, 0);
	cuCtxCreate(&context, 0, CURuntime::device);

	// cuCtxSetLimit(CU_LIMIT_MALLOC_HEAP_SIZE, 10'000'000'000);

	CUmemAllocationProp prop = {};
	prop.type          = CU_MEM_ALLOCATION_TYPE_PINNED;
	prop.location.type = CU_MEM_LOCATION_TYPE_DEVICE;
	prop.location.id   = CURuntime::device;

	size_t granularity_minimum;
	size_t granularity_recommended;
	cuMemGetAllocationGranularity(&granularity_minimum, &prop, CU_MEM_ALLOC_GRANULARITY_MINIMUM);
	cuMemGetAllocationGranularity(&granularity_recommended, &prop, CU_MEM_ALLOC_GRANULARITY_RECOMMENDED);

	println("granularity_minimum:     {:L}", granularity_minimum);
	println("granularity_recommended: {:L}", granularity_recommended);
}

namespace {
string importErrors;
bool frameImportedLayers = false;

void importAssets(const vector<fs::path>& paths) {
	const bool firstImport = editor->scene.world->children.empty();
	bool loadedAsset = false;
	bool loadedProject = false;
	bool firstAssetIsTsog = false;
	for (const auto& path : paths) {
		try {
			importSceneAsset(*editor, path);
			if (!loadedAsset) firstAssetIsTsog = iEndsWith(path.extension().string(), ".tsog");
			loadedAsset = true;
			loadedProject |= fs::is_directory(path) || iEndsWith(path.extension().string(), ".json");
		} catch (const std::exception& error) {
			auto name = path.filename().u8string();
			string message = format("{}: {}", string(name.begin(), name.end()), error.what());
			println(stderr, "Could not import {}", message);
			importErrors += message + "\n";
		}
	}
	if (loadedProject) frameImportedLayers = false; // Project files include a saved camera.
	else if (loadedAsset && firstImport) {
		frameImportedLayers = true;
		if (firstAssetIsTsog) {
			// The TSOG profile's conventional front view has +Y up and looks down -Z.
			Runtime::controls->yaw = 0;
			Runtime::controls->pitch = -glm::half_pi<double>();
		}
	}
}

void finishImport() {
	if (frameImportedLayers) {
		Box3 bounds;
		bool loading = false;
		for (const auto& node : editor->scene.world->children) {
			if (!node->visible) continue;
			if (auto splats = dynamic_pointer_cast<SNSplats>(node); splats && splats->splats) {
				loading |= splats->splats->numSplats > 0;
			}
			auto box = node->getBoundingBox();
			if (box.isDefault()) continue;
			bounds.min = glm::min(bounds.min, box.min);
			bounds.max = glm::max(bounds.max, box.max);
		}
		if (!loading) {
			if (!bounds.isDefault()) {
				Runtime::controls->focus(bounds.min, bounds.max);
				Runtime::controls->radius = std::max(0.1, Runtime::controls->radius);
			}
			frameImportedLayers = false;
		}
	}

	if (!importErrors.empty() && !editor->ovr->isActive()) {
		bool open = true;
		if (ImGui::Begin("Import errors", &open, ImGuiWindowFlags_AlwaysAutoResize)) {
			ImGui::TextUnformatted(importErrors.c_str());
			if (ImGui::Button("Dismiss")) open = false;
		}
		ImGui::End();
		if (!open) importErrors.clear();
	}
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
	if (argc==2 && fs::path(argv[1])=="--mcp-catalog") {
#ifdef SPLATSHOP_ENABLE_MCP
		splat_mcp::printCatalog();
		return 0;
#else
		println(stderr,"MCP was disabled at build time.");
		return 1;
#endif
	}
	initCuda();

	GLRenderer::init();

	SplatEditor::setup();
	editor = SplatEditor::instance;

	{ // load some textures
		int n;
		string imgPath = "./resources/images/symbols.png";
		uint8_t* data = stbi_load(imgPath.c_str(), &Runtime::gltex_symbols_width, &Runtime::gltex_symbols_height, &n, 4);

		int numPixels = Runtime::gltex_symbols_width * Runtime::gltex_symbols_height;
		for(int i = 0; i < numPixels; i++){
			data[4 * i + 0] = 255 - data[4 * i + 0];
			data[4 * i + 1] = 255 - data[4 * i + 1];
			data[4 * i + 2] = 255 - data[4 * i + 2];
		}

		glGenTextures(1, &Runtime::gltex_symbols);
		glBindTexture(GL_TEXTURE_2D, Runtime::gltex_symbols);

		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);	
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, Runtime::gltex_symbols_width, Runtime::gltex_symbols_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
		glGenerateMipmap(GL_TEXTURE_2D);

		stbi_image_free(data);
	}

	{ // load some textures
		int n;
		string imgPath = "./resources/images/symbols_32x32.png";
		uint8_t* data = stbi_load(imgPath.c_str(), &Runtime::gltex_symbols_32x32_width, &Runtime::gltex_symbols_32x32_height, &n, 4);

		int numPixels = Runtime::gltex_symbols_32x32_width * Runtime::gltex_symbols_32x32_height;
		for(int i = 0; i < numPixels; i++){
			data[4 * i + 0] = data[4 * i + 0];
			data[4 * i + 1] = data[4 * i + 1];
			data[4 * i + 2] = data[4 * i + 2];
		}

		glGenTextures(1, &Runtime::gltex_symbols_32x32);
		glBindTexture(GL_TEXTURE_2D, Runtime::gltex_symbols_32x32);

		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);	
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, Runtime::gltex_symbols_32x32_width, Runtime::gltex_symbols_32x32_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
		glGenerateMipmap(GL_TEXTURE_2D);

		stbi_image_free(data);
	}

	// GPUPrefixSums::init();
	// GPUSorting::initSorting();

	Runtime::controls->yaw = -1.325;
	Runtime::controls->pitch = -0.330;
	Runtime::controls->radius = 4.691;
	Runtime::controls->target = {-0.028, -0.100, 2.301};

	vector<fs::path> paths;
	for (int i = 1; i < argc; ++i) {
		if (fs::path(argv[i])=="--ai-assistant" || fs::path(argv[i])=="--tasks") {
#ifdef SPLATSHOP_ENABLE_AI_ASSISTANT
			if (fs::path(argv[i])=="--tasks") {
				if (!assistant::tasksVisible()) assistant::toggleTasks();
			} else if (!assistant::visible()) assistant::toggle();
#else
			println(stderr,"AI Assistant was disabled at build time.");
#endif
			continue;
		}
		if (fs::path(argv[i])=="--mcp") {
#ifdef SPLATSHOP_ENABLE_MCP
			splat_mcp::start(*editor);
#else
			println(stderr,"MCP was disabled at build time.");
#endif
			continue;
		}
		const bool box = fs::path(argv[i]) == "--mesh-proxy-box";
		if ((box || fs::path(argv[i]) == "--mesh-proxy-demo") && i+1 < argc)
			editor->meshProxy.demo(fs::path(argv[++i]),box);
		else paths.emplace_back(argv[i]);
	}
	if (paths.empty() && fs::exists("./splatmodels/scene.json"))
		paths.emplace_back("./splatmodels/scene.json");
	importAssets(paths);

	glfwSetDropCallback(GLRenderer::window, [](GLFWwindow*, int count, const char** names) {
		vector<fs::path> dropped;
		for (int i = 0; i < count; ++i) dropped.push_back(fs::u8path(names[i]));
		importAssets(dropped);
	});

	GLRenderer::loop(
		[&]() { editor->update(); finishImport(); },
		[&]() {
			editor->render();
			editor->editorRuntime->poll();
#ifdef SPLATSHOP_ENABLE_MCP
			splat_mcp::poll(editor->editorRuntime->api());
#endif
#ifdef SPLATSHOP_ENABLE_AI_ASSISTANT
			assistant::poll();
#ifdef SPLATSHOP_SELECTION_TEST_HOST
			extern void pollSelectionTest(SplatEditor&);
			pollSelectionTest(*editor);
#endif
#endif
		},
		[&]() {
#ifdef SPLATSHOP_ENABLE_MCP
			splat_mcp::stop();
#endif
#ifdef SPLATSHOP_ENABLE_AI_ASSISTANT
			assistant::shutdown();
#endif
			editor->cameraStudio->shutdown();
		}
	);

	return 0;
}
