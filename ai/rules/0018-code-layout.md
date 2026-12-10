# Follow local code formatting conventions

Declare component names, including handler names, as
`static constexpr std::string_view kName = "component-name";`. Include
`<string_view>` directly in the file that declares `kName`.

Separate `USERVER_NAMESPACE_BEGIN` and `USERVER_NAMESPACE_END` from adjacent code,
and leave a blank line after a namespace opening. The blank line is optional
when the namespace block contains only forward declarations.

Separate member function declarations with a blank line, except for the
special member functions below.

Special member functions may omit doc comments when they have no special behavior
that needs explaining. Place them consecutively after ordinary constructors, in
this order: copy constructor, move constructor, copy assignment, move assignment,
destructor. Do not put blank lines within this group.

During code review or self-review, check these separators explicitly;
formatter success alone does not establish compliance with local spacing conventions.

