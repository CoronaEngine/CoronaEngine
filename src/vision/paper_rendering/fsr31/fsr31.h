#pragma once

#include "../rendering.h"

namespace vision::papers {

struct Fsr31View {
    float tan_half_fov_y;
    float aspect;
    float near_plane;
    float far_plane;
    bool reset;
    bool interpolate;
};

struct Fsr31Output {
    HardwareBuffer real;
    HardwareBuffer midpoint;
};

class Fsr31 {
   public:
    Fsr31();
    ~Fsr31();

    // Submit only real inputs. The optional midpoint precedes real in presentation order.
    [[nodiscard]] Fsr31Output record(Commands&, const Frame&, Extent display, const Fsr31View&);

   private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace vision::papers
