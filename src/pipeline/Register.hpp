//
// Created by Alex Chi on 2019-07-01.
//

#ifndef RISCV_SIMULATOR_REGISTER_HPP
#define RISCV_SIMULATOR_REGISTER_HPP

namespace step::pipeline {
// Stages read curr; all next latch values become visible on the clock edge.

template<typename T>
class Register {
public:
    const T& read() const { return curr; }
    void write(const T& value) { next = value; }
    void tick() { curr = next; }

private:
    T curr{}, next{};
};

}  // namespace step::pipeline

#endif //RISCV_SIMULATOR_REGISTER_HPP
