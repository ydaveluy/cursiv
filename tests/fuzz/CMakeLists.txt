# libFuzzer harnesses over the example languages: `<name>_text_fuzzer` reads
# arbitrary text, `<name>_documents_fuzzer` documents written from the grammar.
add_custom_target(fuzzers)

function(cursiv_fuzzers name library grammar_header grammar module_header module)
  foreach(kind IN ITEMS text documents)
    set(target ${name}_${kind}_fuzzer)
    add_executable(${target} ${kind}_fuzzer.cpp)
    target_link_libraries(${target} PRIVATE ${library} cursiv::test)
    target_compile_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:Clang,AppleClang>:-fbracket-depth=16384>)
    target_link_options(${target} PRIVATE -fsanitize=fuzzer)
    target_compile_definitions(${target} PRIVATE
        CURSIV_FUZZ_NAME="${name}"
        CURSIV_FUZZ_GRAMMAR_HEADER="${grammar_header}"
        CURSIV_FUZZ_GRAMMAR=${grammar}
        CURSIV_FUZZ_MODULE_HEADER="${module_header}"
        CURSIV_FUZZ_MODULE=${module})
    add_dependencies(fuzzers ${target})
  endforeach()
endfunction()

cursiv_fuzzers(arithmetics arithmeticsCore
    arithmetics/ArithmeticsGrammar.hpp arith::Arith
    arithmetics/generated/Arith/Module.hpp arith::generated::Arith)
cursiv_fuzzers(domainmodel domainmodelCore
    domainmodel/DomainModelGrammar.hpp dm::DomainModel
    domainmodel/generated/DomainModel/Module.hpp dm::generated::DomainModel)
cursiv_fuzzers(requirements requirementsCore
    requirements/RequirementsGrammar.hpp req::Requirements
    requirements/generated/Requirements/Module.hpp req::generated::Requirements)
cursiv_fuzzers(reqtests requirementsCore
    requirements/RequirementsGrammar.hpp req::Tests
    requirements/generated/Tests/Module.hpp req::generated::Tests)
cursiv_fuzzers(statemachine statemachineCore
    statemachine/StateMachineGrammar.hpp sm::SM
    statemachine/generated/SM/Module.hpp sm::generated::SM)
