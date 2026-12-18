#include <Acheron/Animation/FacialSolve.h>

namespace acheron
{
    std::unordered_map<std::string, f32> FacialSolve::solve(const FacialParams& p)
    {
        return {
            { "jawOpen", p.jawOpen },
            { "smile", p.smile },
            { "browRaise", p.browRaise },
            { "eyeBlink", p.eyeBlink },
        };
    }

    void FacialSolve::apply(FacialRig& rig, const FacialParams& p)
    {
        for (const auto& kv : solve(p)) rig.setWeight(kv.first, kv.second);
    }
}