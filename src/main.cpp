#include "DepthDebug.hpp"
#include <pl/Mod.hpp>

class VisualsRevampedMod {
public:
    static VisualsRevampedMod& instance() {
        static VisualsRevampedMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext&) { return true; }
    bool enable(pl::mod::ModContext&) { return visuals::install(); }
    bool disable(pl::mod::ModContext&) { visuals::setActive(false); return true; }
    bool unload(pl::mod::ModContext&) { visuals::setActive(false); return true; }
};

PL_REGISTER_MOD(VisualsRevampedMod, VisualsRevampedMod::instance())
