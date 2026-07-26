#ifndef DYNAMATIC_HLS_FUZZER_VARIABLE_TYPE_SYSTEM
#define DYNAMATIC_HLS_FUZZER_VARIABLE_TYPE_SYSTEM

#include "CounterTypeSystem.h"

#include "llvm/ADT/ImmutableMap.h"
#include "llvm/ADT/StringRef.h"

#include <cassert>
#include <memory>
#include <string>
#include <utility>

namespace dynamatic::gen {

namespace detail {

/// Concatenation of all the 'std::index_sequence's in 'Sequences'.
template <typename... Sequences>
struct ConcatIndexSequences {
  using type = std::index_sequence<>;
};

template <std::size_t... indices>
struct ConcatIndexSequences<std::index_sequence<indices...>> {
  using type = std::index_sequence<indices...>;
};

template <std::size_t... lhs, std::size_t... rhs, typename... Rest>
struct ConcatIndexSequences<std::index_sequence<lhs...>,
                            std::index_sequence<rhs...>, Rest...> {
  using type =
      typename ConcatIndexSequences<std::index_sequence<lhs..., rhs...>,
                                    Rest...>::type;
};

/// 'std::index_sequence' containing just 'index' if it is none of 'excluded'
/// and the empty sequence otherwise.
template <std::size_t index, std::size_t... excluded>
using FilterIndex =
    std::conditional_t<((index == excluded) || ...), std::index_sequence<>,
                       std::index_sequence<index>>;

template <std::size_t... excluded, std::size_t... indices>
constexpr auto complementIndicesImpl(std::index_sequence<indices...>) {
  using Result =
      typename ConcatIndexSequences<FilterIndex<indices, excluded...>...>::type;
  return Result{};
}

/// Returns the 'std::index_sequence' of all indices in '[0, size)' that are not
/// in 'excluded'.
template <std::size_t size, std::size_t... excluded>
constexpr auto complementIndices() {
  return complementIndicesImpl<excluded...>(std::make_index_sequence<size>{});
}

} // namespace detail

/// 'llvm::ImmutableMap' traits for maps from a variable name to 'Value'.
///
/// The library's default traits profile both the key and the value through a
/// 'Profile' member function, which 'std::string' does not have; this profiles
/// the key by its string content instead.
template <typename Value>
struct VariableMapInfo : llvm::ImutKeyValueInfo<std::string, Value> {
  using Base = llvm::ImutKeyValueInfo<std::string, Value>;

  static void Profile(llvm::FoldingSetNodeID &id,
                      typename Base::value_type_ref entry) {
    id.AddString(entry.first);
    llvm::ImutProfileInfo<Value>::Profile(id, entry.second);
  }
};

/// Map from the names of the variables a 'VariableTypeSystem' tracks to the
/// 'Value' each of them is tracked with.
///
/// The map is backed by an immutable (persistent) data structure since typing
/// contexts are copied frequently during generation: copying it is thus cheap,
/// while tracking one more variable only allocates the nodes needed to
/// represent the single new entry, structurally sharing everything else with
/// the map it was derived from.
///
/// Nodes are allocated from a factory that the map does not own: it is owned by
/// the 'VariableTypeSystem' the map belongs to, which therefore has to outlive
/// every context it ever produced.
template <typename Value>
class VariableMap {
  using Map = llvm::ImmutableMap<std::string, Value, VariableMapInfo<Value>>;

public:
  using Factory = typename Map::Factory;

  /// Constructs an empty map, i.e. one tracking no variable at all.
  VariableMap() = default;

  /// Returns the value 'name' is tracked with or null if 'name' is not tracked.
  const Value *lookup(llvm::StringRef name) const {
    return map.lookup(name.str());
  }

  /// Returns whether 'name' is tracked.
  bool contains(llvm::StringRef name) const { return map.contains(name.str()); }

  /// Returns whether no variable at all is tracked.
  bool empty() const { return map.isEmpty(); }

  /// Returns this map with 'name' tracked with 'value', merged (see
  /// 'Value::merge') into the value 'name' is already tracked with, if any.
  /// New nodes are allocated from 'factory', which must be the factory backing
  /// this map if it is not empty.
  [[nodiscard]] VariableMap insert(Factory &factory, llvm::StringRef name,
                                   const Value &value) const {
    assert((!this->factory || this->factory == &factory) &&
           "map must be built by a single factory");

    std::string key = name.str();
    const Value *previous = lookup(name);
    return VariableMap(&factory,
                       factory.add(map, key,
                                   previous ? previous->merge(value) : value));
  }

  /// Returns the union of this map and 'rhs', with the values of the variables
  /// both track merged (see 'Value::merge').
  [[nodiscard]] VariableMap merge(const VariableMap &rhs) const {
    // Both cases also make merging with a default constructed (and therefore
    // factory-less) map work.
    if (rhs.empty())
      return *this;
    if (empty())
      return rhs;

    VariableMap result = *this;
    for (const auto &entry : rhs.map)
      result = result.insert(*factory, entry.first, entry.second);
    return result;
  }

  auto begin() const { return map.begin(); }
  auto end() const { return map.end(); }

private:
  VariableMap(Factory *factory, Map map)
      : factory(factory), map(std::move(map)) {}

  /// Factory backing 'map'. Null if and only if 'map' is empty, as an empty map
  /// is the only one that can be built without a factory.
  Factory *factory = nullptr;
  Map map{nullptr};
};

/// Base class for the typing context of a 'VariableTypeSystem'.
///
/// Concrete type systems derive their own context from this and add whatever
/// state they need on top. The derived context must provide the 'merge' method
/// 'CounterTypeSystem' requires; it should merge the tracked variables through
/// 'mergeVariables' and keep all of its own state as is (see
/// 'VariableTypeSystem' for why).
template <typename Value>
struct VariableTypingContext {
  /// Value the variables of this context are tracked with. Used by
  /// 'VariableTypeSystem' to deduce it from the context.
  using VariableValue = Value;

  /// The variables tracked so far.
  VariableMap<Value> variables;

  /// Returns the value 'name' is tracked with or null if 'name' is not tracked.
  const Value *lookupVariable(llvm::StringRef name) const {
    return variables.lookup(name);
  }

  /// Returns whether 'name' is tracked.
  bool isTracked(llvm::StringRef name) const {
    return variables.contains(name);
  }

protected:
  /// Merges the variables tracked by 'rhs' into the ones tracked by this
  /// context. Meant to be called by the derived context's 'merge'.
  void mergeVariables(const VariableTypingContext &rhs) {
    variables = variables.merge(rhs.variables);
  }
};

/// Value type for variable type systems that only care about *which* variables
/// are tracked rather than about any data attached to them.
struct NoValue {
  NoValue merge(NoValue) const { return {}; }

  bool operator==(NoValue) const { return true; }

  void Profile(llvm::FoldingSetNodeID &) const {}
};

/// CRTP base class for type systems whose job is to track variables -- by name
/// -- through the program and map each of them to a value.
///
/// 'Context' must derive from 'VariableTypingContext', which is what holds the
/// tracked variables; 'Self' is the class deriving from 'VariableTypeSystem'.
///
/// The class is a 'CounterTypeSystem', so all the transfer functions it does
/// not override merge the contexts of every subelement *that has already been
/// generated* into the context of the one being generated. A variable tracked
/// anywhere therefore becomes visible everywhere it can be, no matter in which
/// order the generator happens to walk an AST node's subelements -- which is
/// what makes it unnecessary for a variable tracking type system to force a
/// generation order upon the generator through non-weak dependencies. The
/// tracked variables are the monotonically growing state 'CounterTypeSystem'
/// asks for; the only thing that ever removes a variable is the start of a new
/// scope (see 'clearVariables' and 'getScopedOutputTransferFn').
///
/// Any *other* state a derived context carries is by convention passed strictly
/// downwards, from an AST node to its subelements: the merged context is the
/// one of the node being generated (transfer functions merge *into* the input
/// context), so a derived 'merge' that leaves everything but the variables
/// alone keeps such state flowing down and unaffected by whatever a subelement
/// did with it. 'getMergingTransferFn' with a transformation is how a
/// subelement's own downward state is set.
template <typename Context, typename Self>
class VariableTypeSystem : public CounterTypeSystem<Context, Self> {
public:
  /// Value the tracked variables are mapped to.
  using Value = typename Context::VariableValue;

protected:
  /// Returns 'context' with 'name' tracked with 'value', merged into the value
  /// 'name' is already tracked with, if any.
  [[nodiscard]] Context track(Context context, llvm::StringRef name,
                              const Value &value) const {
    context.variables = context.variables.insert(*factory, name, value);
    return context;
  }

  /// Returns 'context' with every variable dropped, i.e. at the start of a
  /// fresh variable scope.
  [[nodiscard]] static Context clearVariables(Context context) {
    context.variables = {};
    return context;
  }

  /// Returns an 'OutputTransferFn' for 'ASTNode' which merges the variables of
  /// every subelement *except* the ones in 'scoped' into the input context.
  /// The variables tracked while generating the 'scoped' subelements therefore
  /// do not escape 'ASTNode', making each of them a variable scope of its own
  /// (the body of a loop being the canonical example).
  template <typename ASTNode, std::size_t... scoped>
  static auto getScopedOutputTransferFn() {
    using Counter = CounterTypeSystem<Context, Self>;
    return Counter::template getMergingOutputTransferFn<ASTNode>(
        detail::complementIndices<
            std::tuple_size_v<typename ASTNode::SubElements>, scoped...>());
  }

private:
  /// Factory backing every map produced for 'VariableTypingContext::variables'.
  /// Held behind a 'unique_ptr' as the type system itself must stay movable for
  /// conjunction, and as the maps in the contexts point to it.
  std::unique_ptr<typename VariableMap<Value>::Factory> factory =
      std::make_unique<typename VariableMap<Value>::Factory>();
};

} // namespace dynamatic::gen

#endif
