"""Offline features from public shapes and independently generated component keys."""
from collections import Counter, defaultdict
from contextlib import ExitStack
from functools import lru_cache
import json
from pathlib import Path
import re
import unicodedata
import zipfile


def rows(name):
    with Path(name).open(encoding="utf-8") as handle:
        for line in handle:
            yield line.rstrip("\n").split("\t")


# These are classes of primitive roots, never full codes for output characters.
# A pronunciation rule requires a known sound-bearing primitive. Do not apply
# the initial of an arbitrary compound or guess a translation for a new form.
SOUND = frozenset("半不比八大刀豆歹鬥雨月又皮平片米門毛目文瓦午方禾立干甘")
MEANING = {"車": "car", "我": "I", "小": "small", "日": "day", "心": "heart",
           "手": "hand", "木": "tree"}
NUMBERS = dict(zip("〇一二三四五六七八九十", "oersfwlcbkj", strict=True))
ENDINGS = frozenset("aeijklnopxy")


def sound_key(root, reading):
    if root not in SOUND or not reading:
        return ""
    return initial_key(reading)


def initial_key(reading):
    reading = "".join(c for c in unicodedata.normalize("NFD", reading) if not unicodedata.combining(c))
    # ㄩ and ㄧㄡ in these families use the vowel, not orthographic y.
    if reading.startswith(("yu", "you")):
        return "u"
    return reading[:1] if reading[:1].isascii() and reading[:1].islower() else ""


def radical_keys(mapping, splits, sounds):
    """Independent alternatives for named radicals inside a compound only."""
    shape, sound, meaning = {}, {}, {}
    for point in range(0x2F00, 0x2FD6):
        symbol = chr(point)
        root = unicodedata.normalize("NFKC", symbol)
        if root in NUMBERS:
            continue
        parts = splits.get(root, "")
        if len(parts) >= 2 and root not in parts and all(p in mapping for p in parts):
            shape[root] = "".join(mapping[p] for p in parts)
        if root in SOUND or root in MEANING:
            continue
        initials = {initial_key(reading) for reading in sounds.get(root, ())}
        if len(initials) == 1:
            key = initials.pop()
            if key and key != mapping.get(root):
                sound[root] = key
        # A single Unicode radical name gives one reproducible gloss. Never
        # choose amongst multiple translations using the candidate table.
        word = unicodedata.name(symbol).removeprefix("KANGXI RADICAL ")
        if word.isalpha() and word[0].lower() != mapping.get(root):
            meaning[root] = word[0].lower()
    return {"radical_shape": shape, "radical_sound": sound, "radical_meaning": meaning}


def lexical_data(archive):
    sounds, variants, simplified, traditional = {}, defaultdict(set), {}, {}
    totals = {}
    with zipfile.ZipFile(archive) as z:
        for name in ("Readings", "Variants", "IRGSources"):
            for line in z.read("Unihan_" + name + ".txt").decode().splitlines():
                if not line.startswith("U+"):
                    continue
                cp, field, value = line.split("\t")
                if field == "kTotalStrokes" and value.isdecimal():
                    # A region-dependent count needs its own stroke trace.
                    totals[chr(int(cp[2:], 16))] = int(value)
                elif field == "kMandarin":
                    sounds[chr(int(cp[2:], 16))] = value.split()
                elif field in ("kTraditionalVariant", "kSimplifiedVariant"):
                    char = chr(int(cp[2:], 16))
                    forms = tuple(chr(int(n, 16)) for n in re.findall(r"U\+([0-9A-F]+)", value))
                    variants[char].update(forms)
                    direction = simplified if field == "kSimplifiedVariant" else traditional
                    direction[char] = forms
    unique = {c: other for c, choices in variants.items() if len(choices) == 1
              for other in choices if c != other and variants.get(other) == {c}}
    return sounds, unique, simplified, traditional, totals


def regional_widths(totals, traces):
    return totals | {c: len(paths) for c, paths in traces.items()}


def primitives(visual, sounds, aliases):
    for region in visual:
        keys = dict(visual[region])
        for root in SOUND:
            if root in sounds:
                keys[root] = sound_key(root, sounds[root][0 if region == "G" else -1])
        keys.update({root: word[0].lower() for root, word in MEANING.items()})
        keys.update(NUMBERS)
        # Propagate only one-to-one, reversible primitive variants. Do not
        # propagate through chains or overwrite a distinct regional shape.
        inherited = {c: keys[other] for c, other in aliases.items() if c not in keys and other in keys}
        yield region, keys | inherited


def root_source(sequence, explicit):
    """Classify the evidence for keys absent from the direct root inventory."""
    if "?" in sequence:
        return "unresolved"
    sources = {"numeral" if r in NUMBERS else "meaning" if r in MEANING else
               "sound" if r in SOUND else "alias" for r in sequence if r not in explicit}
    if not sources:
        return "explicit"
    return sources.pop() if len(sources) == 1 else "mixed"


def independent_sections(parts, boxes, root):
    # Count the frame only once. Its last stroke is written after the interior.
    if root in boxes and parts.startswith("囗"):
        return "o"
    return ""


def known_tail(last, parts, endings):
    if last == "?":
        last = endings.get(parts[-1], "?")
    return last if last in ENDINGS else "?"


def turning_hook(path):
    """A low rightward turn ending in a rising hook, in upward-positive coordinates."""
    if len(path) < 4:
        return False
    x, y = min(path, key=lambda point: point[1])
    height = max(v for _, v in path) - y
    end, tip = path[-1]
    return (height > 0 and end - x > height / 3 and tip - y > height / 8
            and path[0][1] - y > height / 2)


def unique_alternative(forms, token, original):
    """Keep one distinct alternative, not a regional majority vote."""
    options = {table[token] for table in forms.values()
               if token in table and table[token] != original and "?" not in table[token]}
    return options.pop() if len(options) == 1 else ""


def emit(spelling, tail, number):
    if tail != "?" and tail not in ENDINGS:
        raise ValueError("unrecognized final stroke")
    print(spelling, tail, "?", number, *(["-"] * len(spelling)))


def crossing_keys(geo, crossing, paths, parts, widths, mapping, final, framed):
    """Classify only stroke pairs with an identifiable location in the glyph."""
    if not paths:
        return "", final
    keys = [mapping.get(root, "?") for root in parts]
    if "𠂇" in parts or "十" in parts:
        sizes = [2 if r in ("𠂇", "十") else widths.get(r, 0) for r in parts]
        if all(sizes) and sum(sizes) == len(paths):
            start = 0
            for pos, root in enumerate(parts):
                if root in ("𠂇", "十"):
                    keys[pos] = crossing.classify(geo, paths, start, start + 1) or keys[pos]
                start += sizes[pos] - int(framed and pos == 0 and root == "囗")
    if len(keys) <= 2 and final in ("j", "x"):
        for i in reversed(range(len(paths) - 1)):
            if geo.crossing(paths[i], paths[-1]):
                final = crossing.classify(geo, paths, i, len(paths) - 1) or final
                break
    return "".join(keys), final


def stroke_model(geo, strokes, optics, medians, roots):
    """Run the same geometry over a single, consistent set of glyphs."""
    segmenter = geo.Segmenter(medians, roots)
    endings = {c: strokes.tail(geo, paths) for c, paths in medians.items()}
    widths = {c: len(paths) for c, paths in medians.items()}
    widths.update({c: 1 for c in "丶一丨丿乀"})
    grids = {c: shape for c, paths in medians.items() if (shape := strokes.grid(geo, paths))}
    @lru_cache(None)
    def segment(form, boxed):
        return strokes.split(geo, segmenter, medians[form], boxed)

    @lru_cache(None)
    def recover(form, boxed, classify):
        paths = medians.get(form)
        if not paths or not 4 <= len(paths) <= 24 or segment(form, boxed):
            return ""
        # Do not recompute every segmentation if no three-stroke span qualifies.
        if not any(classify(geo, paths[i:i+3]) for i in range(len(paths) - 2)):
            return ""
        return strokes.split(geo, segmenter, paths, boxed, fallback=classify) or ""

    def analyze(form, parts, mapping, boxed, expression, other, boundary):
        paths = medians.get(form)
        split = segment(form, boxed) if paths and form not in mapping else None
        ordered = optics.visual_order(parts, paths, widths, boxed)
        enclosed = expression.startswith("⿴囗") and strokes.full_frame(geo, paths)
        primary = grids.get(form) or boundary
        if not primary:
            primary = optics.larger_root(parts, other, widths, paths, segmenter.best, enclosed)
            if "?" in primary and split:
                primary = split
            primary = optics.sections(primary, paths, widths, grids, strokes.dots, enclosed)
        return split, ordered, primary, enclosed

    return analyze, endings, widths, recover


def features(geo, strokes, optics, structure, crossing, embedded, data, extra, direct, origins, outputs, clusters):
    visual, ends, shapes = defaultdict(dict), defaultdict(dict), {}
    splits = defaultdict(dict)
    fallback = defaultdict(dict)
    for kind, region, ch, flag, last, parts in rows("shapes.tsv"):
        if kind == "R":
            visual[region][ch] = flag
            ends[region][ch] = last
            splits[region][ch] = parts
        else:
            shapes[region, ch] = (flag, last, parts)
            fallback[region][ch] = parts
    sounds, aliases, simplified, traditional, totals = lexical_data("Unihan.zip")
    keys = dict(primitives(visual, sounds, aliases))
    with Path("simplified.tsv").open("w", encoding="utf-8") as single, \
            Path("conversion.tsv").open("w", encoding="utf-8") as directed:
        for char, variants in sorted(simplified.items()):
            if char in aliases:
                print(char, aliases[char], sep="\t", file=single)
            print(char, *variants, sep="\t", file=directed)
    with Path("traditional.tsv").open("w", encoding="utf-8") as directed:
        for char, variants in sorted(traditional.items()):
            print(char, *variants, sep="\t", file=directed)
    boxes, expressions = set(), {r: {} for r in visual}
    local = {r: {} for r in visual}
    for row in rows("ids.txt"):
        if not row[0].startswith("U+"):
            continue
        _, ch, *forms = row
        if any(f.startswith("⿴囗") for f in forms):
            boxes.add(ch)
        for region, selected in expressions.items():
            preferred = next((f for f in forms if region in f.partition("[")[2]), None)
            if preferred or forms:
                selected[ch] = (preferred or forms[0]).partition("[")[0]
            choices = tuple(f.partition("[")[0] for f in forms if "[" not in f or region in f.partition("[")[2])
            if choices:
                local[region][ch] = choices
    readers = {r: structure.analyzer(expressions[r], keys[r], fallback[r]) for r in keys}
    special = {r: structure.special_enclosure(local[r], visual[r], fallback[r]) for r in keys}
    brief = {r: structure.short_reader(local[r], keys[r], fallback[r],
             {c: t for c, t in ends[r].items() if t in ENDINGS}) for r in keys}
    abbreviations = defaultdict(dict)
    for mode, form, letter in rows("abbreviations.tsv"):
        if len(form) != 1 or len(letter) != 1 or not "a" <= letter <= "z":
            raise ValueError("invalid component shortcut")
        abbreviations[mode][form] = letter

    @lru_cache(None)
    def shortcuts(mode, region):
        return structure.shortcut_reader(expressions[region], keys[region], fallback[region], abbreviations[mode])

    # Existing B2 alternatives carry their original primitive sequence. Read
    # only the shape fields, never reuse an earlier code as an answer.
    alternatives = defaultdict(list)
    successful = {}
    for m, c, f, _, _, roots, origin, _ in rows("decompositions.tsv"):
        if origin == "B2":
            alternatives[m, c, f].append(roots)
            successful.setdefault((m, c), (f, roots))
    # Keep B8 fallback provenance for B9. A simplified output may have
    # several traditional inputs, only one of which could be decomposed.
    with Path("alternate.tsv").open("w", encoding="utf-8") as out:
        for m, c, _, form, _ in rows("scope.tsv"):
            if (m, c) in successful and successful[m, c][0] != form:
                print(m, c, successful[m, c][0], sep="\t", file=out)
    originals = {"G": {}, "T": {}, "J": {}}
    medians = data.read("graphics.txt", geo, originals=originals["G"])
    roots = set().union(*keys.values())
    analyze, endings, widths, recover = stroke_model(geo, strokes, optics, medians, roots)
    native, models, coverage = {}, {}, {}
    by_region = {"G": medians}
    for region, filename in (("T", "graphicsZhHant.txt"), ("J", "graphicsJa.txt")):
        traces = native[region] = data.read(filename, geo, originals=originals[region])
        by_region[region] = data.overlay(medians, traces)
        models[region] = stroke_model(geo, strokes, optics, by_region[region], roots)
        coverage[region] = {"glyphs": len(traces), "available": 0, "new": 0, "different": 0}
    bars, component = {}, {}
    for r, mapping in keys.items():
        # Require one whole glyph or named IDS subtree. Consecutive strokes
        # from neighboring roots can resemble a penetrated pair of bars.
        detected = {c: key for c, paths in by_region[r].items()
                    if len(paths) == 3 and (key := crossing.classify_bars(geo, paths))}
        bars[r] = {c: key for c, key in detected.items() if c not in mapping}
        coverage.setdefault(r, {}).update(larger=0, recovered=0, boundary=0, eye=0, eye_checked=0,
            eye_attempts=0, special=0, proven_merge=0, terminal_glyph=0, terminal_root=0,
            bars_detected=len(detected), bars_unknown=len(bars[r]),
            bars_conflict=sum(c in mapping and mapping[c] != key for c, key in detected.items()))
        component[r] = structure.shortcut_reader(expressions[r], mapping, fallback[r], bars[r])
    sections = defaultdict(dict)
    region_sections = defaultdict(dict)
    largest, selected, radicals, root_widths = {}, {}, {}, {}
    eligible, primary_roots, layers, dotted, dot_keys = {}, {}, {}, {}, {}
    matched = defaultdict(dict)
    for r, mapping in keys.items():
        traces = medians if r == "G" else native[r]
        # Use complete local traces, never the cross-region template overlay.
        grids = {c: segments for c, paths in originals[r].items()
                 if len(segments := strokes.grid(geo, paths, projected=True)) > 1}
        sizes = root_widths[r] = regional_widths(totals, traces)
        largest[r] = structure.maximal_reader(local[r], mapping, fallback[r], sizes)
        eligible[r] = structure.maximal_reader(local[r], visual[r], fallback[r], sizes, unique_roots=True)
        primary_roots[r] = structure.primary_reader(local[r], visual[r], fallback[r], sizes,
                                                    traces, geo.signature, optics, clusters)
        walls = structure.independent_sections(local[r], visual[r], grids)
        dotted[r] = structure.dot_sections(local[r], visual[r], fallback[r], originals[r],
                                            geo.signature, optics, primary_roots[r], walls)
        grouped = structure.fish_sections(local[r], visual[r], fallback[r], primary_roots[r], walls)
        layers[r] = {"engine": None, "grid": grids, "walls": walls, "marks": walls | grouped | dotted[r]}
        # The undotted curved leg belongs to the 九 family (K/k3_3).
        # Preserve the component itself for stroke and terminal comparisons.
        dot_keys[r] = visual[r].copy()
        if "尢" in visual[r] and "九" in visual[r]:
            dot_keys[r]["尢"] = visual[r]["九"]
        selected[r] = {token: expressions[r][token] if expressions[r][token] in forms else forms[0]
                       for token, forms in local[r].items()}
        radicals[r] = {name: embedded.radical_reader(structure, selected[r], mapping, fallback[r], choices)
                       for name, choices in radical_keys(mapping, splits[r], sounds).items()}
    alternatives_by_form = defaultdict(dict)

    def offer(index, family, code, tail):
        if code and (len(code) >= 3 or tail in ENDINGS):
            print(index, family, code, tail, sep="\t", file=extra)

    for index, (mode, char, region, form, _) in enumerate(rows("scope.tsv")):
        number, last, parts = shapes.get((region, form), ("0", "?", "?"))
        # Keep B4's original roots. Only a locally attested whole glyph can
        # override a known ending; a foreign stroke order is not evidence.
        traces = endings if region == "G" else models[region][1]
        local_paths = medians if region == "G" else native[region]
        stroke = traces.get(form) if form in local_paths else None
        # Only an unambiguous local enclosure outranks the declared ending.
        # A box seen in stroke data alone remains ordinary stroke evidence.
        expressions_here = local[region].get(form, ())
        mapping = keys[region]
        def flatten(token):
            return token if token in mapping else fallback[region].get(token, "")

        # Decide the complete root stream before truncation or completion.
        # Only use a local expression for positional rules when unambiguous.
        angled = special[region](form)
        candidates = largest[region](form) if form not in mapping else ()
        resolved = angled or structure.choose_largest(parts, candidates, root_widths[region])
        if form in mapping and "?" in resolved:
            resolved = form
        if resolved != parts:
            coverage[region]["special" if angled else "recovered" if "?" in parts else "larger"] += 1
        # Equal total strokes do not prove containment. Keep the width-only
        # result separately to quantify this decision without old codes.
        covered = angled or resolved == parts or structure.covers_roots(parts, resolved, local[region])
        if covered and not angled and resolved != parts:
            coverage[region]["proven_merge"] += 1
        before_boundaries = resolved
        if not angled and form not in mapping and len(expressions_here) == 1:
            expr = expressions_here[0]
            split = optics.interleaved(selected[region], expr, resolved, flatten)
            if not split and "?" in resolved:
                split = optics.enclosure(expr, flatten)
            if split and all(r in mapping for r in split):
                coverage[region]["boundary"] += int(split != resolved)
                resolved = split
            elif form in local_paths and ("丶" in resolved or "⿲" in expr):
                coverage[region]["eye_attempts"] += 1
                ordered = optics.sibling_order(structure.parse(expr), resolved, local_paths[form],
                                               local_paths, geo.signature)
                if ordered:
                    coverage[region]["eye_checked"] += 1
                    coverage[region]["eye"] += int(ordered != resolved)
                    resolved = ordered
        proven = resolved if covered else parts
        # Decide which roots may compete *before* ranking them. In particular,
        # a spelling variant is not evidence of an interchangeable shape.
        direct_roots = visual[region]
        qualified = angled or parts
        if not angled and form not in direct_roots:
            choice = structure.choose_largest(parts, eligible[region](form), root_widths[region])
            if choice != parts and structure.covers_roots(parts, choice, local[region], widths=root_widths[region]):
                qualified = choice
            if qualified == before_boundaries and all(r in direct_roots for r in resolved):
                qualified = resolved
        labels = [root_source(seq, direct_roots) for seq in (resolved, proven, qualified)]
        streams = [(parts, parts, False, direct), (angled or parts, parts, False, direct),
                   (resolved, resolved, True, direct), (proven, proven, True, direct),
                   (qualified, qualified, False, origins)]
        for name, boundaries in layers[region].items():
            sequence = primary_roots[region](form, boundaries)
            streams.append((sequence, sequence, False, outputs[name]))
        for column, (sequence, base, extended, output) in enumerate(streams):
            frames = [expr.startswith("⿴囗") for expr in expressions_here] if base.startswith("囗") else ()
            framed = 2 if frames and all(frames) else int(stroke == "o" or any(frames))
            keys_here = dot_keys[region] if output is outputs["marks"] else direct_roots
            letters_b4 = "".join(keys_here.get(p, mapping.get(p, "?") if extended else "?") for p in sequence)
            root_tail = ends[region].get(sequence[-1], "?")
            evidence = stroke
            terminal = ()
            if len(sequence) < 3:
                # Only inspect the terminal stroke. A dot after a hook is a dot.
                target = form if form in local_paths else sequence[-1]
                if target in local_paths:
                    if last not in ENDINGS and root_tail not in ENDINGS:
                        evidence = "l" if turning_hook(local_paths[target][-1]) else traces.get(target)
                    if ((column == 1 or output in outputs.values()) and framed != 2
                            and "?" not in letters_b4 and form not in NUMBERS):
                        terminal = originals[region][target][-1]
                        if column == 1:
                            coverage[region]["terminal_glyph" if target == form else "terminal_root"] += 1
            # A resegmented primitive no longer owns its old terminal class.
            declared = last
            if output in (outputs["walls"], outputs["marks"]) and form in direct_roots and sequence != form:
                declared = root_tail
            # Read an upper dot first, but it is still the final written stroke.
            if output is outputs["marks"] and form in dotted[region]:
                declared = ends[region]["丶"]
            record = f"{ord(form)} {letters_b4} {declared} {root_tail} {evidence or '?'} {framed}"
            if terminal:
                # The older hook heuristic can hide a crossing. Carry the
                # whole-shape relationship separately from that baseline.
                observed = traces.get(target) or "?"
                confirmed = crossing.whole_relation(geo, originals[region][target], observed)
                record += f" {observed} {confirmed or '?'} " + " ".join(str(n) for point in terminal for n in point)
            print("\t".join([*labels, record]) if output is origins else record, file=output)
        if form in mapping and form not in visual[region] and "?" in parts:
            parts = form
        # The visual chain supplies the main form. Only use geometry for the
        # entire final stroke, never a stroke imported from a shortened key.
        declared = last
        last = known_tail(declared, parts, ends[region])
        closing = independent_sections(parts, boxes, form)
        final = closing or endings.get(form) or last
        ids = expressions[region]
        crossed = optics.interleaved(ids, ids.get(form, ""), parts, flatten) if form not in mapping else ""
        other = [r for r in alternatives[mode, char, form] if r != parts]
        # Single-reading control. Start with the shape, never an output code.
        # A confirmed enclosure or interleaving defines a boundary first.
        paths = medians.get(form)
        boundary = optics.enclosure(ids.get(form, ""), flatten) if form not in mapping else ""
        shape = form, parts, mapping, form in boxes, ids.get(form, ""), other, crossed or boundary
        split, ordered, primary, enclosed = analyze(*shape)
        # Recompose the first viable shape with its own ending. A converted
        # output can have more than one possible traditional source form.
        alternate, sequence = successful.get((mode, char), (form, "?"))
        alternate_tail = shapes.get((region, alternate), ("", "?", ""))[1]
        alternate_tail = known_tail(alternate_tail, sequence, ends[region])
        fire, ordered_frame = structure.regional(form, parts, ids, flatten, region == "G")
        other = (other + ["?", "?"])[:2]
        trees = readers[region](form)
        # Preserve the frozen B5–B12 controls, including the original B7
        # fallback. New readings use their own final root below.
        for roots, tail in ((parts, last), (parts, final), (split or "?", final),
                            (ordered or "?", final), (crossed or "?", final),
                            (other[0], final), (other[1], final), (primary, final),
                            *((r, known_tail(last, r, ends[region])) for r in trees),
                            (sequence, alternate_tail),
                            *((r, structure.completion(parts, r, last, ends[region]))
                              for r in (fire, ordered_frame))):
            spelling = "".join(mapping.get(r, "?") for r in roots)
            emit(spelling, tail, number)
        emit(shortcuts(mode, region)(form) or "?", final, number)
        if number == "1":
            continue

        if bars[region]:
            own = bars[region].get(form)
            offer(index, "bars", own or component[region](form), final)
        if form not in mapping:
            regional = models.get(region) if form in native.get(region, {}) else None
            retry = regional[3] if regional else recover
            seq = retry(form, form in boxes, crossing.classify_bars)
            if seq:
                keys_used = "".join(r if r in "gq" else mapping.get(r, "?") for r in seq)
                ending = closing or (regional[1].get(form) if regional else None) or final
                offer(index, "bars", keys_used, ending)

        def letters(sequence):
            return "".join(mapping.get(r, "?") for r in sequence)

        if form not in mapping:
            local_tail = (endings if region == "G" else models[region][1]).get(form)
            for name, read in radicals[region].items():
                for code in read(form):
                    offer(index, name, code, closing or local_tail or last)
            if len(candidates) == 1 and candidates[0] != parts:
                matched[region][form] = candidates[0]
            for seq in candidates:
                end = independent_sections(seq, boxes, form) or known_tail(declared, seq, ends[region])
                offer(index, "maximal", letters(seq), end)
                # If the root-based ending and the local pen stroke disagree,
                # compare both, keeping the evidence sources separate.
                if len(seq) <= 2 and not closing and local_tail and local_tail != end:
                    offer(index, "maximal_tail", letters(seq), local_tail)

        # Keep a single alternative *before* truncation and completion.
        # TW_SIMPLIFIED shares the written T forms and never supplies a donor.
        if mode != "TW_SIMPLIFIED" and form not in mapping:
            alternative = next((s for s in other if "?" not in letters(s)), None)
            if alternative:
                alternatives_by_form[region][form] = alternative

        for seq in (*trees, primary, *other, split):
            if seq and len(seq) <= 2 and seq != parts:
                offer(index, "own_tail", letters(seq), known_tail(declared, seq, ends[region]))
        for seq in brief[region](form):
            offer(index, "same_key", letters(seq), known_tail(declared, seq, ends[region]))
        levels = optics.visual_order(parts, paths, widths, form in boxes, levels=True)
        if levels and levels != ordered:
            offer(index, "tiers", letters(levels), final)
        if paths:
            code, tail = crossing_keys(geo, crossing, paths, parts, widths, mapping, final, enclosed)
            if code != letters(parts) or tail != final:
                offer(index, "crossings", code, tail)
        # A last component can have its own stroke data even when the
        # enclosing compound has none. Use only a complete, known root.
        if not paths and not closing and len(parts) <= 2 and parts[-1] in endings:
            offer(index, "local_tail", letters(parts), endings[parts[-1]])
        if "?" not in primary and primary != parts and form not in mapping:
            sections[region][form] = primary

        # Use the input glyph before output conversion. Missing glyphs keep
        # the complete control reading, even if a root template changed.
        if form not in native.get(region, {}):
            continue
        local_paths = native[region][form]
        coverage[region]["available"] += 1
        coverage[region]["new"] += int(not paths)
        coverage[region]["different"] += int(bool(paths) and paths != local_paths)
        read, tails, sizes, _ = models[region]
        local_split, order, section, frame = read(*shape)
        if form not in mapping and section != parts and section and all(c in mapping for c in section):
            region_sections[region][form] = section
        tail = closing or tails.get(form) or last
        # Retain even an abstention for the one-reading replacement control.
        print(index, "native_sections", letters(section) or "?", tail, sep="\t", file=extra)
        offer(index, "native_tail", letters(parts), tail)
        if local_split:
            offer(index, "native_split", letters(local_split), tail)
        if order:
            offer(index, "native_visual", letters(order), tail)
        for seq in (crossed, *other):
            if seq and seq != "?":
                offer(index, "native_variant", letters(seq), tail)
        code, end = crossing_keys(geo, crossing, local_paths, parts, sizes, mapping, tail, frame)
        if code != letters(parts) or end != tail:
            offer(index, "native_variant", code, end)

    Path("stroke-coverage.json").write_text(json.dumps(coverage, sort_keys=True), encoding="ascii")

    # Resolve embedded components only after collecting the shape of every
    # standalone section. A child's supplementary key is never part of a root.
    nested = {r: embedded.reader(structure, expressions[r], keys[r], fallback[r], sections[r]) for r in keys}
    changes = {}
    for r, mapping in keys.items():
        raw = fallback[r]
        # Never translate a component by a many-to-one correspondence.
        # A regional match to the original is already represented.
        foreign, paired = {}, {}
        for token, original in raw.items():
            foreign[token] = unique_alternative(fallback, token, original)
            if token in aliases:
                paired[token] = unique_alternative(fallback, aliases[token], original)
        compact = {c: seq[0] + seq[-1] for c, seq in raw.items() if len(seq) >= 3}
        changes[r] = {name: embedded.variants(structure, expressions[r], mapping, raw, choices)
                      for name, choices in (("inner_local", alternatives_by_form[r]),
                                            ("inner_regional", foreign), ("inner_alias", paired),
                                            ("inner_edges", compact))}
        initial = {c: seq[0] for c, seq in raw.items() if len(seq) >= 2}
        alias_edges = {c: seq[0] + seq[-1] for c, seq in paired.items() if len(seq) >= 3}
        changes[r].update({name: embedded.bounded(structure, expressions[r], mapping, raw, choices)
                           for name, choices in (("bounded_alias", paired), ("bounded_edges", compact),
                                                 ("bounded_initial", initial), ("alias_edges", alias_edges))})
        # These two controls use only local or untagged structures. Other
        # regional IDS are not evidence for the boundaries of this glyph.
        for name, choices in (("maximal_inner", matched[r]), ("regional_inner", region_sections[r])):
            changes[r][name] = embedded.bounded(structure, selected[r], mapping, raw, choices)
    usage = defaultdict(Counter)
    for index, (_, _, region, form, _) in enumerate(rows("scope.tsv")):
        number, declared, _ = shapes.get((region, form), ("0", "?", "?"))
        if number == "1":
            continue
        seq = nested[region](form)
        if seq:
            tail = known_tail(declared, seq, ends[region])
            offer(index, "embedded", "".join(keys[region].get(c, "?") for c in seq), tail)
        for name, read in changes[region].items():
            for token, variant in read(form):
                tail = independent_sections(variant, boxes, form) or known_tail(declared, variant, ends[region])
                if len(variant) >= 3 or tail in ENDINGS:
                    usage[name][token] += 1
                    offer(index, name, "".join(keys[region][c] for c in variant), tail)
    Path("component-usage.json").write_text(json.dumps(usage, sort_keys=True), encoding="ascii")


if __name__ == "__main__":
    # Isolated subprocess. Load only the staged geometry modules.
    from types import ModuleType
    def load(name):
        module = ModuleType(name)
        exec(compile(Path(name + ".py").read_bytes(), name + ".py", "exec"), module.__dict__)
        return module

    geo, strokes = load("geometry"), load("segmentation")
    visual = load("visual_order")
    tested = strokes.tests(geo, visual)
    assert tested == ENDINGS
    Path("tested.txt").write_text(str(len(tested)), encoding="ascii")
    assert sound_key("刀", "dāo") == "d" and sound_key("雨", "yǔ") == "u"
    assert sound_key("又", "yòu") == sound_key("又", "yo\u0300u") == "u"
    assert not sound_key("林", "lin") and MEANING["車"][0] == "c"
    with Path("contexts.tsv").open("w", encoding="utf-8") as extra, \
            Path("primary.txt").open("w", encoding="ascii") as direct, \
            Path("root-origin.tsv").open("w", encoding="ascii") as origins, \
            ExitStack() as stack:
        outputs = {name: stack.enter_context(Path(name + ".txt").open("w", encoding="ascii"))
                   for name in ("engine", "grid", "walls", "marks")}
        features(geo, strokes, visual, load("structure"), load("crossing"), load("embedded"),
                 load("stroke_data"), extra, direct, origins, outputs, load("roots").clusters)
