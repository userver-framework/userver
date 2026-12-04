# Follow local code formatting conventions

Separate `USERVER_NAMESPACE_BEGIN` and `USERVER_NAMESPACE_END` from adjacent code,
leave a blank line after a namespace opening, and separate member function
declarations with a blank line, except for the special member functions below.

Special member functions may omit doc comments when they have no special behavior
that needs explaining. Place them consecutively after ordinary constructors, in
this order: copy constructor, move constructor, copy assignment, move assignment,
destructor. Do not put blank lines within this group.

During code review or self-review, check these separators explicitly;
formatter success alone does not establish compliance with local spacing conventions.

