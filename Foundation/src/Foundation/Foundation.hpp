#pragma once

#include <Foundation/Types.hpp>
#include <Foundation/Concepts.hpp>
#include <Foundation/Cxx26.hpp>
#include <Foundation/DynamicLibrary.hpp>
#include <Foundation/Hash.hpp>
#include <Foundation/Half.hpp>
#include <Foundation/Wide.hpp>
#include <Foundation/WideTraits.hpp>
#include <Foundation/ShaderLayout.hpp>
#include <Foundation/Constants.hpp>
#include <Foundation/NumericConcepts.hpp>
#include <Foundation/Math.hpp>
#include <Foundation/Color.hpp>
#include <Foundation/UString.hpp>
#include <Foundation/UText.hpp>
#include <Foundation/UFormat.hpp>
#include <Foundation/Iter.hpp>
#include <Foundation/ParIter.hpp>
#include <Foundation/Embed.hpp>
#include <Foundation/ConsoleDiagnostic.hpp>
#include <Foundation/Log.hpp>
#include <Foundation/LogSink.hpp>
#include <Foundation/ThrottledLog.hpp>
#include <Foundation/Diagnostics.hpp>
#include <Foundation/Trace.hpp>
#include <Foundation/Cpu/CpuId.hpp>
#include <Foundation/Cpu/CpuTopology.hpp>
#include <Foundation/Cpu/SimdMath.hpp>
#include <Foundation/Memory.hpp>
#include <Foundation/RamUsage.hpp>
#include <Foundation/Utils.hpp>
#include <Foundation/CacheDirectory.hpp>
#include <Foundation/Stopwatch.hpp>
#include <Foundation/Watchdog.hpp>
#include <Foundation/FramePacer.hpp>
#include <Foundation/Cli.hpp>
#include <Foundation/Version.hpp>

using b8 [[maybe_unused]] = SFT::Foundation::b8;
using f16 [[maybe_unused]] = SFT::Foundation::f16;
using f32 [[maybe_unused]] = SFT::Foundation::f32;
using f64 [[maybe_unused]] = SFT::Foundation::f64;
using f128 [[maybe_unused]] = SFT::Foundation::f128;
using f256 [[maybe_unused]] = SFT::Foundation::f256;
using i8 [[maybe_unused]] = SFT::Foundation::i8;
using i16 [[maybe_unused]] = SFT::Foundation::i16;
using i32 [[maybe_unused]] = SFT::Foundation::i32;
using i64 [[maybe_unused]] = SFT::Foundation::i64;
using i128 [[maybe_unused]] = SFT::Foundation::i128;
using i256 [[maybe_unused]] = SFT::Foundation::i256;
using isize [[maybe_unused]] = SFT::Foundation::isize;
using u8 [[maybe_unused]] = SFT::Foundation::u8;
using u16 [[maybe_unused]] = SFT::Foundation::u16;
using u32 [[maybe_unused]] = SFT::Foundation::u32;
using u64 [[maybe_unused]] = SFT::Foundation::u64;
using u128 [[maybe_unused]] = SFT::Foundation::u128;
using u256 [[maybe_unused]] = SFT::Foundation::u256;
using usize [[maybe_unused]] = SFT::Foundation::usize;
using USlice [[maybe_unused]] = SFT::Foundation::USlice;
using USlicePattern [[maybe_unused]] = SFT::Foundation::USlicePattern;
using TextConversionError [[maybe_unused]] = SFT::Foundation::TextConversionError;
using ustr [[maybe_unused]] = SFT::Foundation::ustr;
using UString [[maybe_unused]] = SFT::Foundation::UString;
using SFT::Foundation::slice_from;
using SFT::Foundation::uslice;
