import hashlib

from tools.check_public_tree import ROOT, WORKER, local_links, published_binaries


def test_code_spans_are_not_links():
    assert local_links("Use stock `vt[0](0x0690)` and ``a`[1](0x10)``.") == []


def test_local_links_are_collected():
    assert local_links("[a](docs/a.md) then `code` then [`b.c`](b.c#L3)") == ["docs/a.md", "b.c"]


def test_web_and_anchor_links_are_skipped():
    assert local_links("[w](https://example.com) [s](#section)") == []


def test_unpaired_backtick_does_not_hide_links_on_other_lines():
    assert local_links("stray ` here\n[a](a.md)\nanother ` there") == ["a.md"]


def test_published_binaries_match_their_recorded_hash():
    binaries = published_binaries()
    assert WORKER in binaries
    for relative, expected in binaries.items():
        assert hashlib.sha256((ROOT / relative).read_bytes()).hexdigest() == expected, relative
