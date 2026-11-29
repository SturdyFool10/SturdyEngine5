// A program that links only the merged static library: proves libSturdyEngine.a carries the engine and everything beneath it.
#include <Foundation/Foundation.hpp>

int main() {
    SFT::Foundation::log_info("merged engine archive linked");
    return 0;
}
