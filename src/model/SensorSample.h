#pragma once

// one reading of the three sensors. field names follow the status JSON of assignment 3.4.
// the assignment does not state the units, so none is encoded in the names (design.md, Appendix B)
struct sensor_sample {
    double temperature = 0.0;
    double humidity = 0.0;
    double acceleration = 0.0;
};
