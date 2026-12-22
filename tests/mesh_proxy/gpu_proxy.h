// Included in the hybrid test harness to use the same CUDA context and NVRTC options.
void testMeshProxyGpu(CUmodule module) {
    mesh_proxy::Splat src{{0.3f,0.4f,0.1f},{0.2f,0.1f,0.05f},{1,0,0,0},0.8f,1};
    mesh_proxy::Binding binding{};
    for (auto& links:binding.links) links[0]={0,1};
    auto rows=upload<mesh_proxy::Splat>({src});
    auto links=upload<mesh_proxy::Binding>({binding});
    auto rest=upload<vec3>({{0,0,0},{1,0,0},{0,1,0}});
    auto moved=upload<vec3>({{1,0,0},{2,0,0},{1,1,0}});
    auto faces=upload<glm::uvec3>({{0,1,2}});
    auto gain=upload<vec3>({vec3(0.5f),vec3(0.5f),vec3(0.5f)});
    auto colors=upload<ushort4>({{100,200,300,400}});
    auto p=upload<vec3>({{2,2,2},vec3(0)});
    auto r=upload<vec3>({vec3(0),vec3(0)});
    auto q=upload<vec4>({vec4(0),vec4(0)});
    auto out=upload<ushort4>({{1,2,3,4},{}});
    unsigned count=1;
    int move=1,fixed=1,light=1;
    auto evaluate=[&]{
        launch(module,"evaluateProxy",1,32,{&count,&rows,&links,&rest,&moved,&faces,&gain,
            &colors,&move,&fixed,&light,&p,&r,&q,&out});
    };
    auto read=[]<class T>(T* ptr) {
        T value;
        check(cuMemcpyDtoH(&value,CUdeviceptr(ptr),sizeof(T)));
        return value;
    };
    evaluate();
    if (read(p)!=vec3(2) || glm::length(read(p+1)-src.mean-vec3(1,0,0))>1e-5f ||
        glm::length(read(r+1)-src.scale)>1e-5f || read(out).x!=1 ||
        std::abs(int(read(out+1).x)-50)>1 || read(out+1).w!=400)
        throw std::runtime_error("GPU mesh translation, row selection or light gain");
    move=light=0;
    evaluate();
    if (read(p+1)!=src.mean || read(r+1)!=src.scale || read(q+1)!=src.rotation || read(out+1).x!=100)
        throw std::runtime_error("GPU preview reset");
    auto depth=upload(std::vector<float>(mesh_proxy::shadowSide*mesh_proxy::shadowSide,5.0f));
    glm::mat3 transform(1);
    vec3 offset(0);
    float strength=0.5f;
    launch(module,"castProxyShadow",1,32,{&count,&p,&colors,&out,&depth,&transform,&offset,&strength});
    if (read(out).x!=50 || read(out).w!=400)
        throw std::runtime_error("GPU shadow receiver");
}
