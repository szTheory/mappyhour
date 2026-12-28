#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A fail-closed reader for the YAML subset the workflows use.

The action-pin verifier scans workflow text. This reader returns the lines it
can model and refuses, with exactly one reason word, every construct it cannot:
a non-empty flow collection, an anchor, an alias, a tag, a duplicate mapping
key within one mapping scope, a document marker, or input it cannot bound. It
never prints and never carries a path.
"""

import re

# Bound on the text this reader will model.
LIMIT = 64 * 1024

# Every reason a refusal can give.
FLOW = "flow"
ANCHOR = "anchor"
ALIAS = "alias"
TAG = "tag"
DUPLICATE = "duplicate"
DOCUMENTS = "documents"
INPUT = "input"

# A block scalar header value: | or >, an optional chomping or indentation
# indicator in either order, and an optional trailing comment.
BLOCK = re.compile(r"^[|>](?:[+-][0-9]?|[0-9][+-]?)?\s*(?:#.*)?$")


class Refused(Exception):
    """The text holds a construct this reader cannot model; the argument is
    one of the reason words above."""


def _unquote(text):
    """A scalar key without its matching quotes."""
    text = text.strip()
    if len(text) >= 2 and text[0] in "'\"" and text[-1] == text[0]:
        return text[1:-1]
    return text


def _split_key(content):
    """The (key, value) of a mapping line, or None when it is not one."""
    length = len(content)
    if not length:
        return None
    if content[0] in "'\"":
        quote = content[0]
        index = 1
        while index < length:
            char = content[index]
            if quote == '"' and char == "\\":
                index += 2
                continue
            if char == quote:
                if quote == "'" and index + 1 < length \
                        and content[index + 1] == "'":
                    index += 2
                    continue
                break
            index += 1
        else:
            return None
        key = content[1:index]
        index += 1
        while index < length and content[index] in " \t":
            index += 1
        if index < length and content[index] == ":" \
                and (index + 1 == length or content[index + 1] in " \t"):
            return key, content[index + 1:].strip()
        return None
    for index, char in enumerate(content):
        if char == ":" and (index + 1 == length
                            or content[index + 1] in " \t"):
            return content[:index].strip(), content[index + 1:].strip()
    return None


def _check_node(node):
    """Refuse a flow collection, anchor, alias or tag at the start of a node."""
    node = node.strip()
    if not node:
        return
    first = node[0]
    if first in "'\"":
        # A quoted scalar is a literal; a quoted "*" is not an alias.
        return
    if first == "[":
        raise Refused(FLOW)
    if first == "{":
        if node.split(" #", 1)[0].rstrip() == "{}":
            return
        raise Refused(FLOW)
    if first == "&":
        raise Refused(ANCHOR)
    if first == "*":
        raise Refused(ALIAS)
    if first == "!":
        raise Refused(TAG)


class _Scopes:
    """The seen keys at each mapping indent, reset by a dedent or a list dash."""

    def __init__(self):
        self.stack = []

    def reset(self, indent):
        """Start a fresh mapping scope at indent, dropping deeper ones."""
        while self.stack and self.stack[-1][0] >= indent:
            self.stack.pop()

    def key(self, indent, name):
        """Record a key in the mapping at indent, refusing a duplicate."""
        while self.stack and self.stack[-1][0] > indent:
            self.stack.pop()
        if not self.stack or self.stack[-1][0] < indent:
            self.stack.append([indent, set()])
        seen = self.stack[-1][1]
        if name in seen:
            raise Refused(DUPLICATE)
        seen.add(name)


def lines(text):
    """The workflow lines this reader can model, or Refused(reason)."""
    if not isinstance(text, str):
        raise Refused(INPUT)
    if not text.strip():
        raise Refused(INPUT)
    try:
        if len(text.encode("utf-8")) > LIMIT:
            raise Refused(INPUT)
    except UnicodeEncodeError:
        raise Refused(INPUT)
    result = []
    scopes = _Scopes()
    block = None
    for raw in text.splitlines():
        indent = len(raw) - len(raw.lstrip())
        if block is not None:
            if not raw.strip():
                continue
            if indent > block:
                continue
            block = None
        if raw.lstrip().startswith("#"):
            continue
        stripped = raw.lstrip()
        if stripped.startswith("---") or stripped.startswith("..."):
            raise Refused(DOCUMENTS)
        position = indent
        item = False
        while position < len(raw) and raw[position] == "-":
            if position + 1 < len(raw) and raw[position + 1] not in " \t":
                break
            position += 1
            while position < len(raw) and raw[position] in " \t":
                position += 1
            item = True
        content = raw[position:]
        if not content:
            if item:
                scopes.reset(position)
            result.append(raw)
            continue
        if content[0] in "?:" and (len(content) == 1
                                   or content[1] in " \t"):
            _check_node(content[1:])
            if item:
                scopes.reset(position)
            result.append(raw)
            continue
        if item:
            scopes.reset(position)
        pair = _split_key(content)
        if pair is None:
            _check_node(content)
            result.append(raw)
            continue
        key, value = pair
        _check_node(key)
        _check_node(value)
        scopes.key(position, _unquote(key))
        # Keep a uses: key visible even when its value is a block indicator
        # or absent, so the classifier still refuses it.
        if BLOCK.match(value) and _unquote(key) != "uses":
            block = indent
            continue
        result.append(raw)
    return result
