#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <filesystem>
#include <string>
#include <vector>
#pragma endregion

using std::string;
using std::vector;

namespace SFT::Core::Slang {

                                                                                                   
                                                                                                  
       
                                                           
                                               
                                            
                            
                            
    enum class ShaderTargetFormat {
        Spirv,
        Dxil,
        Hlsl,
        Glsl,
        Metal,
        Wgsl,
        /// Shader Model 5.1 bytecode (FXC): what Direct3D 12 drivers that predate DXIL (below Shader Model 6.0) take. Only produced on Windows,
        /// where Slang finds the d3dcompiler.
        Dxbc,
    };

    /// The two formats Direct3D 12 consumes as compiled bytecode.
    [[nodiscard]] constexpr bool is_direct3d_bytecode(ShaderTargetFormat format) noexcept {
        return format == ShaderTargetFormat::Dxil || format == ShaderTargetFormat::Dxbc;
    }

                                                                                                        
                                                                                                         
                                                             
    enum class ShaderStage {
        Unknown,
        Vertex,
        Hull,
        Domain,
        Geometry,
        Fragment,
        Compute,
        RayGeneration,
        Intersection,
        AnyHit,
        ClosestHit,
        Miss,
        Callable,
        Mesh,
        Amplification,
        Dispatch,
    };

                                                                                                      
                                               
    enum class ShaderOptimizationLevel {
        None,
        Default,
        High,
        Maximal,
    };

                                                                                                 
    struct ShaderMacro {
        UString name;
        UString value;
    };

                                                                                                         
                                                                                                           
    struct ShaderTarget {
        ShaderTargetFormat format = ShaderTargetFormat::Spirv;
        UString profile = "spirv_1_5";
    };

                                                                                                         
                                                                                         
    struct ShaderEntryPointRequest {
        UString name;
        ShaderStage stage = ShaderStage::Unknown;
    };

                                                                                                            
                                                                                                         
       
                                                                                                       
                                                                                                  
                                                                                     
                                                   
                                                                              
                                                                                                        
       
              
                                  
                                                                                              
                                                    
                                                          
          
                                                                                           
           
    struct ShaderCompileOptions {
        vector<ShaderTarget> targets = {ShaderTarget{}};
        vector<ShaderEntryPointRequest> entry_points;
        vector<std::string> search_paths; ///< UTF-8 directories (see `shader_path_from_utf8`)
        vector<ShaderMacro> macros;
        ShaderOptimizationLevel optimization = ShaderOptimizationLevel::Default;
        b8 allow_glsl_syntax = false;
        b8 skip_spirv_validation = false;
        b8 enable_effect_annotations = false;
    };

                                                                                                       
                                                                                                          
                                                                                                  
    struct ShaderBytecode {
        ShaderTargetFormat target = ShaderTargetFormat::Spirv;
        UString profile;
        UString entry_point;
        vector<byte> bytes;
    };

} // namespace SFT::Core::Slang
