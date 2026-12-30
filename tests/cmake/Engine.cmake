# The tests of an engine source on its own: the stages of the generator, then
# the reader.
foreach(_test
    generator/Generate
    generator/GrammarPrinter
    grammar/Lower
    grammar/Optimize
    grammar/Worklist
    grammar/WritesOnce
    lexer/LexAutomaton
    parser/Bits
    parser/Closers
    parser/EmitDrive
    parser/Lr1
    parser/Pack
    parser/Prefixes)
  get_filename_component(_name ${_test} NAME)
  cursiv_test(${_name}_test engine/${_test}_test.cpp cursiv::gen)
endforeach()
foreach(_test
    parser/Explorer
    parser/Machine
    parser/Match
    parser/Routes
    parser/Split
    recovery/Unclosed)
  get_filename_component(_name ${_test} NAME)
  cursiv_test(${_name}_test engine/${_test}_test.cpp)
endforeach()
target_compile_definitions(Generate_test PRIVATE
    CURSIV_TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}")
cursiv_test(CharClass_test engine/lexer/CharClass_test.cpp cursiv::gen duallrGenerated)

cursiv_grammar(asciiword engine/AsciiWordGrammar.hpp tasciiword::Words)
cursiv_grammar(asciiwordbytes engine/AsciiWordGrammar.hpp tasciiword::Bytes)
cursiv_test(AsciiWord_integration_test engine/AsciiWord_integration_test.cpp
    asciiwordGenerated asciiwordbytesGenerated)

cursiv_grammar(lexicalbackendslr engine/LexicalBackendsGrammar.hpp tlexbackends::Suite)

cursiv_grammar(characterslr engine/CharactersGrammar.hpp tchars::Lr)

# Trivia: ignored terminals that tie, trivia that is no bracket, the text an
# implied token's condition reads, and a newline a block entry does not read.

cursiv_grammar(trivialr engine/TriviaGrammar.hpp ttrivia::Lr)

cursiv_grammar(regionboundarylr engine/RegionBoundaryGrammar.hpp tregionboundary::Suite)
cursiv_test(RegionBoundary_integration_test engine/RegionBoundary_integration_test.cpp
    regionboundarylrGenerated)

# An operator written in place as a sequence reads as an unnamed data rule.
cursiv_grammar(infixoperatorslr engine/InfixOperatorsGrammar.hpp toperators::Suite)
# Prefix and postfix levels in a precedence table, and where a line break ends
# an operand.
cursiv_grammar(unarylevelslr engine/UnaryLevelsGrammar.hpp tunary::Suite)

cursiv_grammar(eofregionlr engine/EofRegionGrammar.hpp teofregion::Suite)

cursiv_grammar(eofpurelr engine/EofRegionGrammar.hpp teofregion::PureBase)

cursiv_grammar(guardedclimblr engine/GuardedClimbGrammar.hpp tguardedclimb::Base)

cursiv_grammar(predicatelr engine/PredicateGrammar.hpp tpredicate::Suite)

# Documented, plain and inline alternatives that give the same values, and
# words a state of joined alternatives reads as its stack expects.
cursiv_grammar(branchvalueslr engine/BranchValuesGrammar.hpp tbranch::Suite LALR)

cursiv_grammar(asttreelr engine/AstTreeGrammars.hpp ttree::Combined)

# The conformance cases of the grammar reference.
cursiv_grammar(conformancelr engine/ConformanceGrammars.hpp tconformance::Suite)

cursiv_test(RecursiveTerminals_integration_test engine/RecursiveTerminals_integration_test.cpp
    lexicalbackendslrGenerated)
cursiv_test(LexicalBackends_integration_test engine/LexicalBackends_integration_test.cpp
    lexicalbackendslrGenerated)
cursiv_test(Characters_integration_test engine/Characters_integration_test.cpp
    characterslrGenerated)
cursiv_test(Trivia_integration_test engine/Trivia_integration_test.cpp
    trivialrGenerated)
cursiv_test(InfixOperators_integration_test engine/InfixOperators_integration_test.cpp
    infixoperatorslrGenerated unarylevelslrGenerated)
cursiv_test(EofRegion_integration_test engine/EofRegion_integration_test.cpp
    eofregionlrGenerated eofpurelrGenerated)
cursiv_test(GuardedClimb_integration_test engine/GuardedClimb_integration_test.cpp
    guardedclimblrGenerated)
# The generator's command: the conflicts and warnings it reports, the outputs
# it refuses to write, and the directory it shares.
if(NOT CMAKE_CROSSCOMPILING)
  add_test(NAME generator_command COMMAND ${CMAKE_COMMAND}
      -DGUARDED=$<TARGET_FILE:guardedclimblr_gen>
      -DFACTORING=$<TARGET_FILE:conformancelr_gen>
      -DCONDITIONS=$<TARGET_FILE:unarylevelslr_gen>
      -DFLAGS=$<TARGET_FILE:asttreelr_gen>
      -DINDENT=$<TARGET_FILE:indent_gen>
      -P ${CMAKE_CURRENT_LIST_DIR}/generator_command.cmake)
endif()
cursiv_test(AstTree_integration_test
    "engine/AstTree_integration_test.cpp;engine/AstMaterialise_cases.cpp;engine/DirectiveSequence_cases.cpp"
    asttreelrGenerated)
cursiv_test(Conformance_integration_test
    "engine/Conformance_integration_test.cpp;engine/ConditionContract_cases.cpp;engine/Predicate_cases.cpp;engine/BranchValues_cases.cpp;engine/Recalled_cases.cpp"
    conformancelrGenerated predicatelrGenerated branchvalueslrGenerated)
set_target_properties(AstTree_integration_test Conformance_integration_test PROPERTIES
    UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 0)
cursiv_timeout(Conformance_integration_test 30)
cursiv_timeout(InfixOperators_integration_test 30)
cursiv_timeout(LexicalBackends_integration_test 30)
cursiv_timeout(RecursiveTerminals_integration_test 30)

# Guards that decide where a token ends: a keyword under a
# complemented word boundary, and a passable refusal past a terminal's head.
cursiv_grammar(lexguardslr engine/LexGuardsGrammar.hpp tlexguards::Main)
# A token that starts with a blank behind an assertion.
cursiv_grammar(lexblankheadlr engine/LexGuardsGrammar.hpp
    tlexguards::BlankHead)
cursiv_test(LexGuards_integration_test engine/LexGuards_integration_test.cpp
    lexguardslrGenerated lexblankheadlrGenerated)
