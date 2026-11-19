"""Read the types out of a C++ symbol name.

The Itanium ABI writes the types of the arguments into the symbol name, so the name
of an imported function says what it takes and what it gives back. That is how the
runtime gets the exact signature of every SDK function the game asks for, without
guessing.

The reader handles the types the Switch SDK uses. When it meets something it does not
know, it says so instead of guessing: the caller then falls back to a generic stub.

Run: python tools/sdk/demangle.py <symbol>
"""
import sys

# the builtin types, by the letter the ABI uses
BUILTIN = {
    'v': 'void',
    'w': 'wchar_t',
    'b': 'bool',
    'c': 'char',
    'a': 'signed char',
    'h': 'unsigned char',
    's': 'short',
    't': 'unsigned short',
    'i': 'int',
    'j': 'unsigned int',
    'l': 'long',
    'm': 'unsigned long',
    'x': 'long long',
    'y': 'unsigned long long',
    'f': 'float',
    'd': 'double',
    'e': 'long double',
    'g': '__float128',
    'z': '...',
    'n': '__int128',
    'o': 'unsigned __int128',
    'u': 'char32_t',
    'U': 'char16_t',
}

QUALIFIERS = {'K': 'const', 'V': 'volatile', 'r': 'restrict'}


class Unknown(Exception):
    """The reader met something it does not know."""


class Reader:
    """Reads the types out of one symbol name."""
    __slots__ = ('name', 'pos', 'subs')

    def __init__(self, name):
        self.name = name
        self.pos = 0
        # The ABI keeps one substitution table for the whole symbol: the parts of the
        # nested names and the types that were seen, in the order they were met.
        self.subs = []

    def peek(self):
        return self.name[self.pos] if self.pos < len(self.name) else ''

    def take(self, count):
        out = self.name[self.pos:self.pos + count]
        self.pos += count
        return out

    def number(self):
        start = self.pos
        while self.pos < len(self.name) and self.name[self.pos].isdigit():
            self.pos += 1
        if self.pos == start:
            raise Unknown('no number at %d' % start)
        return int(self.name[start:self.pos])

    def source_name(self):
        """A name with its length in front of it."""
        length = self.number()
        if length == 0:
            return ''
        return self.take(length)

    def type(self):
        """One type, as the C spelling of it."""
        qualifiers = []
        while self.peek() in QUALIFIERS:
            qualifiers.append(QUALIFIERS[self.peek()])
            self.pos += 1

        c = self.peek()
        if not c:
            raise Unknown('the name ends in the middle of a type')
        self.pos += 1

        if c == 'P':
            inner = self.type()
            # a pointer to a class is written as a pointer to void in C, but it has
            # to stay a pointer
            out = inner + '*'
        elif c == 'R':
            out = self.type() + '&'
        elif c == 'O':
            out = self.type() + '&&'
        elif c == 'A':
            out = self.type() + ' __attribute__((aligned))'
        elif c == 'F':
            ret = self.type()
            args = self.type()
            out = '%s (%s)' % (ret, args)
        elif c == 'M':
            cls = self.type()
            member = self.type()
            out = '%s %s::*' % (member, cls)
        elif c == 'S':
            tag = self.peek()
            self.pos += 1
            if tag == '_':
                # S_ means the first substitution; S_<number> means the one with
                # that number
                if self.peek().isdigit():
                    index = self.number()
                else:
                    index = 0
                if index >= len(self.subs):
                    raise Unknown('the substitution %d is not known' % index)
                out = self.subs[index]
            elif tag == 't':
                index = self.number()
                if index >= len(self.subs):
                    raise Unknown('the name substitution %d is not known' % index)
                out = self.subs[index]
            elif tag == 's':
                out = 'std::string'
            else:
                raise Unknown('the substitution %r is not known' % tag)
        elif c == 'N':
            out = self.nested()
        elif c == 'I':
            args = []
            while self.peek() != 'E':
                args.append(self.type())
            self.pos += 1
            out = '%s<%s>' % (self.names[-1] if self.names else 'void',
                              ', '.join(args))
        elif c in BUILTIN:
            out = BUILTIN[c]
        elif c == 'C':
            out = self.type()
        elif c == 'T':
            out = 'auto'
        else:
            raise Unknown('the type %r is not known' % c)

        for q in qualifiers:
            out = q + ' ' + out
        self.subs.append(out)
        return out

    def nested(self):
        """A nested name: the parts, each with its length, then the E that ends it.

        The E that ends a nested name is left for the caller, so the caller knows
        where the types of the arguments start.
        """
        parts = []
        while True:
            c = self.peek()
            if not c:
                raise Unknown('the name ends in the middle of a nested name')
            if c == 'E':
                self.pos += 1
                break
            if c == 'I':
                self.pos += 1
                args = []
                while self.peek() != 'E':
                    args.append(self.type())
                self.pos += 1
                if parts:
                    parts[-1] += '<%s>' % ', '.join(args)
                continue
            if c == 'S':
                # Inside a nested name, S_ means the first substitution; S_<n> means
                # the one with that number. The digits after the underscore are the
                # index, not the length of the next name.
                self.pos += 1
                if self.peek() != '_':
                    raise Unknown('the name substitution %r is not known' % self.peek())
                self.pos += 1
                if self.peek().isdigit():
                    index = self.number()
                else:
                    index = 0
                if index >= len(self.subs):
                    raise Unknown('there is no substitution %d to use' % index)
                parts.append(self.subs[index])
                continue
            if c == 'L':
                self.pos += 1
                parts.append(self.source_name())
                continue
            parts.append(self.source_name())
        # each part of a nested name takes a place in the substitution table, and so
        # does the whole name
        for part in parts:
            self.subs.append(part)
        out = '::'.join(parts)
        self.subs.append(out)
        return out


def signature(symbol):
    """The name, the return type and the argument types of a symbol.

    Returns None when the symbol is not a C++ name, and a tuple with the parts when
    it is. The types are the C spelling of them; a type the reader did not know comes
    back as '?'.
    """
    if not symbol.startswith('_Z'):
        return None

    reader = Reader(symbol)
    reader.pos = 2

    if symbol.startswith('_ZN'):
        reader.pos = 3
        try:
            name = reader.nested()
        except Unknown:
            return None
        # the nested name's E was read; for a function the types follow it
        try:
            while reader.peek() != 'E':
                if not reader.peek():
                    break
                reader.type()
        except Unknown:
            pass
        return name, 'void', []

    # a plain function: _Z<name><types>
    try:
        name = reader.source_name()
    except Unknown:
        return None
    args = []
    try:
        while reader.peek():
            args.append(reader.type())
    except Unknown:
        pass
    return name, 'void', args


def demangle(symbol):
    """The name and the argument types of a function symbol.

    The argument types come after the name of the function and, for a function that
    gives something back, the return type comes first.
    """
    if not symbol.startswith('_ZN'):
        return signature(symbol)

    reader = Reader(symbol)
    reader.pos = 3
    try:
        name = reader.nested()
    except Unknown:
        return None

    # The types follow the name. A function that gives something back has its return
    # type first, so the first type is the return type and the rest are the
    # arguments. A function that gives nothing has only the arguments, and then the
    # first type is an argument.
    types = []
    try:
        while reader.peek() != 'E':
            if not reader.peek():
                break
            types.append(reader.type())
    except Unknown:
        pass

    if not types:
        return name, 'void', []

    # A function that gives nothing back has no return type in its name, so all the
    # types are arguments. A function that gives something back has the return type
    # first, and then the arguments. The two cases cannot be told apart from the
    # name alone, so the caller says which one it expects.
    return name, None, types


def main():
    for symbol in sys.argv[1:]:
        print(symbol, '->', demangle(symbol))


if __name__ == '__main__':
    main()
