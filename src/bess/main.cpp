#include "application.h"
#include "args_parser.h"
#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/scene_base.h"
#include "crash_detail_helper.h"
#include <filesystem>
#include <iostream>

bool isValidStartDir();
bool validateStartDir(char **argv);
Bess::AppStartupFlags prepareFlags(const AppArgs &args);

class TestEntity : public Bess::Canvas::ISceneEntity {};

int main(int argc, char **argv) {

    // Bess::Canvas::ComponentsScene scene;
    // scene.init();
    //
    // auto ent1 = std::make_shared<TestEntity>();
    // auto ent2 = std::make_shared<TestEntity>();
    // auto ent3 = std::make_shared<TestEntity>();
    // auto ent4 = std::make_shared<TestEntity>();
    //
    // auto err = scene.addEntity(ent1);
    // err = scene.addEntity(ent2);
    // err = scene.addEntity(ent3);
    // err = scene.addEntity(ent4);
    //
    // auto state = scene.getSceneState();
    // state->getSceneTree()->print();
    //
    // std::cout << "POST REPARENTING" << std::endl;
    //
    // state->reparentEntity(ent2->getId(), ent1->getId());
    // state->reparentEntity(ent3->getId(), ent2->getId());
    // state->reparentEntity(ent4->getId(), ent1->getId());
    // state->getSceneTree()->print();
    //
    // state->removeEntity(ent2->getId());
    // state->getSceneTree()->print();
    //
    // state->removeEntity(ent2->getId());
    // state->getSceneTree()->print();

    if (!validateStartDir(argv)) {
        std::cerr << "[-] Wrong working directory. Expected 'assets/' folder."
                     "Exiting."
                  << std::endl;
        return -1;
    }

    SETUP_CRASH_DETAIL_HELPER

    AppArgs args;
    parseArgs(argc, argv, args);
    auto flags = prepareFlags(args);

    Bess::Application app;

    try {
        app.init(args.projectFile, flags);
        app.run();
    } catch (const std::exception &e) {
        std::cerr << e.what() << std::endl;
#ifdef DEBUG
        const std::stacktrace st = std::stacktrace::current();
        std::cerr << st << std::endl;
#endif
        throw e;
        return -1;
    }

    return 0;
}

Bess::AppStartupFlags prepareFlags(const AppArgs &args) {
    Bess::AppStartupFlags flags = Bess::AppStartupFlag::none;
    if (args.disablePlugins) {
        flags |= Bess::AppStartupFlag::disablePlugins;
    }
    return flags;
}

bool isValidStartDir() {
    return std::filesystem::exists("assets");
}

bool validateStartDir(char **argv) {
    if (isValidStartDir()) {
        return true;
    }

    const std::filesystem::path exePath = std::filesystem::absolute(argv[0]);
    const std::filesystem::path exeDir = exePath.parent_path();
    std::filesystem::current_path(exeDir);

    return isValidStartDir();
}
