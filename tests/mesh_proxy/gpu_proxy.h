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

    // Check a partial warp, a translated/nonuniform layer and a rotated
    // selection. Existing selection flags do not participate in the test.
    auto positions=upload<vec3>({{0,0,0},{1,0,0},{0,1.5f,0},{0,0,0},{0,0,3}});
    auto flags=upload<unsigned>({FLAGS_SELECTED,0,0,FLAGS_DELETED,0});
    auto mask=upload<unsigned char>({1,1,1,1,1});
    auto selected=upload<unsigned>({0});
    unsigned deleted=FLAGS_DELETED;
    count=5;
    glm::mat4 layer(1);
    layer[0][0]=2;
    layer[3]=vec4(3,-1,0,1);
    mesh_proxy::SelectionBox box{{3,-1,0},{4,1,1}};
    mesh_proxy::BoxQuery query{};
    auto checkMask=[&](unsigned expected) {
        query.regions[0]=box.region();
        check(cuMemsetD32(CUdeviceptr(selected),0,1));
        launch(module,"selectProxyBoxes",1,32,{&count,&positions,&flags,&deleted,&layer,&query,&mask,&selected});
        unsigned bits=0;
        for (unsigned i=0;i<count;++i) bits|=unsigned(read(mask+i))<<i;
        if (bits!=expected || read(selected)!=unsigned(std::popcount(expected)))
            throw std::runtime_error("GPU box preview mask or unique count");
    };
    query.count=1;
    checkMask(0b00011);
    box.setRotation(glm::mat3(vec3(0,1,0),vec3(-1,0,0),vec3(0,0,1)));
    checkMask(0b00101);
    box.size.x=1;
    checkMask(0b00001);
    box.center.x+=10;
    checkMask(0);
    box.center.x-=10;
    query.count=2;
    query.regions[1]=mesh_proxy::SelectionBox{{3,-1,1.5f},{1,1,4}}.region();
    checkMask(0b10001);
    if (read(flags)!=FLAGS_SELECTED || read(flags+3)!=FLAGS_DELETED)
        throw std::runtime_error("Box preview modified source flags");
}
