"""Blind generation and independent comparison of component-level rules."""
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
import runpy
import shutil
import subprocess


BASE = "135cd3479ca9b8601d2c65fea6dcb640efffe3c34935a64ecc7e2cf0a7180246"
FROZEN = "af2fd5b3ac70a24e321e1f108d2f4d248e529b5907367c598b06d3c18c23fc7c"
VISUAL_FREEZE = "c7b1a7888c4b9428ec662996933a8ec6a16cfe17643e1e7d1eff8cda3d754c8c"
ORDER_FREEZE = "54e288789dddfe8f6996c2b8fac078485e9986c85b0725568343b9a3c0c06855"
RANK_FREEZE = "565ec32d6239dcc0a7c0e5c19c6caff67ff3f6b278373de560484c58e0dd371b"
SINGLE_FREEZE = "a6c8148c807bf8dff8427d99bd54567112dfca3dd9b62d189511f7060f305d66"
SUPPLEMENT_FREEZE = "fd11af001dd235d09bf0d3349cfa67fab2930b27e245608419ab3d7d91b0021a"
INTEGRATED_FREEZE = "ba6922ed85c282d582930e1da45af0bb29466c7780adbfa2f9515f25b28c66ee"
PROJECTION_FREEZE = "0995b10b09754bf9a0798058d5a73327073e94167181964cef63acb2219e9471"
PROJECTED_FREEZE = "1d31eaf8608c5d506435d7d7b7d1f48b6d018ec696337f01f885f017b099a948"
VACANT_FREEZE = "5deeaeb48a72e916f80540598b2a31b26df4557a0ef29966123b92e48fa58c4e"
SHORT_FREEZE = "6da022585dd4b40e79333b120713515ff60b3c87c9994523d2dcf3235028fc84"
RULES = ("roots", "ending", "segments", "visual", "interleaved", "alternative1", "alternative2")
TREES = ("literal", "folded", "recursive")
REGIONAL = ("recovered", "fire", "inside")
CONVERSIONS = ("traditional_input", "other_form")
SPELLINGS = ("contracted", "quick", "symbols")
CONTEXT = ("own_tail", "same_key", "tiers", "crossings", "local_tail", "embedded")
LOCAL = ("native_tail", "native_split", "native_sections", "native_visual", "native_variant")
COMPONENTS = ("inner_local", "inner_regional", "inner_alias", "inner_edges")
BOUNDED = ("bounded_alias", "bounded_edges", "bounded_initial", "alias_edges")
PROPAGATION = (*BOUNDED, "shared_form", "directed_form")
GLYPHS = ("kana_forms", "compat_forms", "phonetic_forms", "drawn_forms")
MAXIMUM = ("maximal", "maximal_tail", "maximal_inner", "regional_inner")
RADICALS = ("radical_shape", "radical_sound", "radical_meaning")
ROOT_TRIALS = ("unified", "proven", "qualified")
LESSONS = {"engine": "SECTIONS", "grid": "FRAMES", "walls": "WALLS", "marks": "DOTS",
           "boundary": "BOUNDARY", "layout": "FURTHER", "families": "FAMILIES", "outlines": "OUTLINES"}
READERS = tuple(LESSONS)
PRIMARY_TRIALS = (*ROOT_TRIALS, "traced", "confirmed", *READERS)
DIRECT = ("initial", "completed", "angled", "sealed", "canonical", *PRIMARY_TRIALS)
SINGLE_KEY_STAGES = ("components", "propagation", "glyphs", "largest")
COLUMNS = (*RULES, "sectioned", *TREES, "alternate", "fire", "inside", "contracted")
STRIDE = len(COLUMNS)
RECOVERY = ("roots", "ending", "alternate", "sectioned", "recursive")
PRIORITIES = {"basic": ("roots",), "recovered": RECOVERY,
              "fire": ("fire", *RECOVERY), "inside": ("inside", "fire", *RECOVERY)}
REGIONAL_ORDER = "58b50d8dde36a8397e79aec1068cba3ec4dd46a5866922f52d0d3fd040d4b5c7"
REGIONAL_FREEZE = "a2142bb312616c0939808ee67143287848385dd0df4d1aea7bb0725d45486181"
FILLED_ORDER = "693ead70f44e455d11e3ee1eba97e7a591e9224a6e912812b48f0b1f53a936d5"
TRANSFER_FREEZE = {
    "outlines_direct": "1d4e314bbaee7bd55cd4659ee2e4fba1f1f738518ffaacca406926f773ffc5b8",
    "outlines_order": "0a92f392d1253d06a37ea5692e2829e7b0590284dfc0529dfd2f85b8f7108235",
    "families_direct": "fb9b4642832cc0a88b78e2e2b92e01115a0608d6cc0a8623dc2f01eb8aaaead1",
    "families_order": "75dc16d444030587fbacb7cbbf8e5930dbbc025c40e9bbd32d206d738a771a33",
    "layout_direct": "c973779377c83ddc93219ba061558a1341cf5b799d4f7c57f809b14031a62294",
    "layout_order": "2deabaa4d8457764d155304034d7109bac1971d0a3180bd873e7e5b9d9f9443b",
    "boundary_direct": "420515075d709f05042f39c2def80706cf54de7b3073004ec274fe1985b5decd",
    "boundary_order": "3da0e52101cbe736d7dbdf9c29680b4c57cdac40123bb31ab82aa2056984af1d",
    "marks_direct": "a526ac18231fb023e48b0cf4a2cd9275b903ba162e213b810eb751d59ed781ba",
    "marks_order": "8aa299352a888219cd7bb0e0c8c2af2ccbbf134bc5f7e86e5cb384f335bd1167",
    "walls_direct": "93860e5bca0e816add81070cc54fcfb07c7c6547c19bc59c8804764dbd78c8d2",
    "walls_order": "b15499a1eb42dade60f8bf929a6a5d34fa6ddf6d86f949e75e2042f9b61b3593",
    "grid_direct": "27090e33146bdc63ef2a1afff436723f10bd0993942dab4ab6a2db60c58099cd",
    "grid_order": "73791a54a1df504d8a03e8ffadcf043c9ec76484c9d123f7edc11e3fae31147a",
    "engine_direct": "3a58ae64846d8d6dffafe46c562e91f0c8402e6ccbecb9a93bf2675926ef0a3c",
    "engine_order": "4894b1fd9740887eec1571c887a68e26cd8576d01c7adf1e969b8f38fa01193c",
    "confirmed_order": "c3cabfc2fe349f0b0fdc58ba2ee24e4d899280328be52f3fac45bf4de393bfbf",
    "terminal_proof": "7a606d6ad0a823d9c61368230ae27c23a83b525174142959e11a844edcdda9be",
    "traced_order": "3707229d990e7968c36cb7472d477e733b3c515b8081b066a83812b4fe1b4f81",
    "qualified_order": "7aed3913f367bef75830ee226ece2bd37c7b0eb4410749222b965c3523163099",
    "root_origins": "f5051233202ae6e9ea7765ace3bcc79ddb67705f3824fe6529f7ceb351f36c2b",
    "proven_order": "4ac2b4cd95af8d181063633b9c79cd944b747c246eda898e80c5672a1f87f30e",
    "unified_order": "9e4c95015cdbcad66c857fee998f1774df7c5969c157eb16592b611327d6a176",
    "sealed_order": "76d7734b29a9b5687db2f47e80efdc149f6967d9bbdd58411ac55889339e0cf7",
    "canonical_order": "c3cabfc2fe349f0b0fdc58ba2ee24e4d899280328be52f3fac45bf4de393bfbf",
    "priority_source": "0d731d2e08cbf52aa75ac54416d5e4d3c89e86689e91dbdb8fad451c8d82a434",
    "initial_order": "2f7cd449f16538f06a6f04e51533c60cfcee588cac317da52d188e65c8a47397",
    "completed_order": "c7b5e4233e951972fa027260d342009dd79ee76579116dc5f0cd98a6651d7dc5",
    "angled_order": "735047057bd12a0a257a9c712bbbf14fd33bba261fd7bebf2edc66b6e5f55021",
    "raw_four_order": "ae8306156884b6aeae9206fff12c728fbd5d2df3341d370c4510d97fd3d47be1",
    "visible_order": "7332f14e115b098c911f99108dacbae8ae0c4fc7d3cb17cc941381912e301493",
    "kept_four_order": "4d6b80d8b9e727c7f3fa0a606f391093b9920048f5bc902b5153256db2f63262",
    "four_key": "fe48f6d3a6daab48456cdc7ffdd28bf60d156b35d072a6fb63377fa4d4f3a738",
    "radical_paths_order": "a5fcdf532bd7a95914f9d9d3cf209929bd16adb3e9dcca475d993e93fbfc9627",
    "radicals_order": "0152bbfea056211202bd375b779d627a07facfc6e904b220e41b7a09a9b3c818",
    "radical_shape_order": "6e20250c28a262211707c22235aa3752ddd03ba5a7c3e938718d265f065a4515",
    "radical_sound_order": "6f3099d01f280608b8f90f987716f565c0f716d8a162dbbb2323a320d8e8a563",
    "radical_meaning_order": "66cca60e7684107fe80a3358372ea18ca6a6dece94f8e3ca4b7c9d4c621c8b07",
    "largest": "a1b530443c15d2ee1eef29c943aa03fea4ef54332c0710d8f5d410722ca172fd",
    "largest_order": "ff782ba77f5df7d8d60046ea7fc08389cd3bf63d3c85f4328f5167aa81495c4a",
    "maximal_order": "334b0ea72e4f3b806c488b06e30cb1948760dead996e6c7e765cdbdd9fff3d6b",
    "maximal_tail_order": "630b39963390832a9304b01f23a5a318f8fc57fcab5c21468c47a1ec47a8c613",
    "maximal_inner_order": "6474188a76f93dcb399b3b97b10c4760074033f0ce0c45f4ef827cbfa47400e4",
    "regional_inner_order": "f64ea188c189a7f2c6ab3de09581d8c4a7b62b97264834f1eb1ce2a4d5d93402",
    "glyphs": "e3ae0ef2e9cb46580d0357f2c2ead4e8dfd8b3b2615ff23b61278e3a85cece97",
    "glyphs_order": "00f9d8905b79beba70c2b94e694bca6cb25b914b68b915011aebb338bd22e517",
    "kana_forms_order": "475f9450e4cc475103814a2f3e1498b04bbe9467c8de81f074d7b0fe5e3add39",
    "compat_forms_order": "1c886da50ad823ef430117593ba531158bc796e4d9615530334e42952b87541f",
    "phonetic_forms_order": "4a74445aae7e41699ddc6a7109e5e46299a67f727034e7c2b5a733adb31e48f0",
    "drawn_forms_order": "a4ee467de4074ec699b9afdbf3c5eaf429fefbdac141467fb7a2f1686e7f4c1d",
    "menus_order": "caf90900d019bd5c355e67c8876fa30db1407620d2a3e16dc8521b9b4d134c66",
    "evidence_order": "eb4deef674585e2a320b7a2f73e848492cca97feb0359c6b5200a747f5defd5b",
    "propagation": "c1df88bd69d40eb8ab0f6b51f51749cdd29c60a9a64f0f11612b7ceaf01fa135",
    "propagation_order": "00f9d8905b79beba70c2b94e694bca6cb25b914b68b915011aebb338bd22e517",
    "bounded_alias_order": "2e173e1ae897c14b5d8ea9b9b627b1e87ee94a671284fe841fc3431775d3f08e",
    "bounded_edges_order": "75689a027788837c7e3071456af1404e8cffddebea06a9010b5916a5833a384c",
    "bounded_initial_order": "ada15719f6e0073d9ba228ed34a9da445e4fedd2ff035a646d8087ff078e36f1",
    "alias_edges_order": "0e70a03844014cc0b5d57b678899aeaec23f53bc1f2eb532228e34ca6bb33741",
    "shared_form_order": "96b1b7371463dcea7b962e3677b1633f33041a731532e1ead48205f89d7c2309",
    "directed_form_order": "6e5984c19efa670910cd193c814cc6efb67db23349785f7b56b8ccb1bea494d2",
    "components": "0a75b9d562a6567920673ab54b6bf80a56be9a7aa52f24e2b17638bf82b31f1e",
    "components_order": "c7a31d1417b32dbee15243c5348be5f3af281cd838bb1ae61d9108e603fad8f2",
    "inner_local_order": "d40f24c673c2b6f6f1aca9a03cf6066a5d20f24edfdb192afe39cde63baeb222",
    "inner_regional_order": "1e35966c86d35bc8ee35ccbc24ff60a3e843f9cf4faba52c2a47d93bc89de796",
    "inner_alias_order": "d433fe4abb7175305cc2d4ba447f3ef11ebe17704b281e99abfd177a31340f7b",
    "inner_edges_order": "40be83b875feda7ac752f5b432430272f1c0ef5420aa38ccaa3cf051becb4223",
    "bars_order": "1c1b61ef9e1dd020334370a9b3cc772283d05bc502af7bb78aa87fb09c5beb21",
    "localized": "9b7d1e5a3b1297c4ba6d6d6cfe27449e2f9653d5464f7170e10e8b16dae3f5b4",
    "localized_order": "93d1a3d92725a5a57a682fb0396c6d7d6e4747dbcbbcb6993299ae4ac7f8c1e0",
    "substitution_order": "360f55c1557645e2529c7a11fd7eb105b454715f5647a2636a814b3134462e93",
    "native_tail_order": "6420e9fc35ed6d020cb0aff14e7c502508f079083d20741dcc11aa2f3caedfbb",
    "native_split_order": "7c913f2654827064d4a36db818a13810033eb14f5d0c18eb0e38952c5b4dc89f",
    "native_sections_order": "a134a119c48cd615dc3ec25a83e15d5dcc637623db9037b18e2fa9a872ed0f74",
    "native_visual_order": "dfcc33026c0a6ee285f78d74b05118083f2d58a402ff0b66f99f5675972d40c1",
    "native_variant_order": "336479ad85b4374b99717c04ac1a54820a60898557a7aa786e55556abe54a7c4",
    "contextual": "ef342228daa399322408bfd1b512d0cee1b67309f53241480525c0101f4e04aa",
    "contextual_order": "c2e475159889d530f0c4e2c183f38767caf546a9ef3802a4343bb83b92e0afe8",
    "own_tail_order": "8e0b5e23b5853be6edf9a19a1961bd918241e4c98a45e4b0734ee8895d50446e",
    "same_key_order": "dfcc33026c0a6ee285f78d74b05118083f2d58a402ff0b66f99f5675972d40c1",
    "tiers_order": "70721e69f243c2e22df2f5ca58eafff9e15353f826a15be0ba13c216df5f4c5b",
    "crossings_order": "eb3bffb38d3aee927036472575a846b21129cb3ef66695296e28cebbdb99e9a1",
    "local_tail_order": "d7579105e0ca4007637fbd1728ed237969f755a2624495f29e42648dbe9c39df",
    "embedded_order": "4112e8953c1a8d9637b15ec173ae07cab9fdf81550d3cac7acdfa3dfc28e6cab",
    "spelling": "c87a17a2e15890ebb25816ef9c9fd349aa208530bd6bf35fe04449ff14cb92e3",
    "spelling_order": "73ad8b26d2006b218b5e8ff7359de3114dad848a23bce4a6ab6c79c76db2803c",
    "contracted_order": "c1520d67fc04b3ffb5fbdc857ba4cdbcf39e81b43efe76c5a41487b4398b6799",
    "quick_order": "b19acacacda06011731c92a313500cff2ae200bf0ce12e20d9841b81b4588fd6",
    "symbols_order": "14c45fa1607cd1c5ac87671572d4eb5ba9727c017bff2726768c34f725769a02",
    "converted": "68f9f7741e6824031d64c56e36a833158ba261eb56a307f294072fd544a30710",
    "converted_order": "9c33bb671225549425d428ada7444d786f9d14c5aa70096ac6837b723b6392bc",
    "traditional_input_order": "4b1b7494ae8552fb63f814b2d7062e4318528a1e1a6b81ef5400cd75a20cb0d1",
    "other_form_order": "b6e48c248f7ff6813956c719fe5fc58742fc721344939f603016eeea18f01e21",
    "paths_order": "94959ff8b1e93f28a5e02bc3a4c76abacf93261bd0305f16086cd2e72f91ec73",
    "common_order": "e3c91de52380c7882e70da0d12087741228961cabbf4ad95e0164ed38ee1f7e5",
    "variant_order": "588ca80d042faf3d885b1420141fe9754ffba1df12fabdd83961089f3abf31eb",
    "transferred_order": "c98809116703d124c8f078b27d4b9db8117aee079e139429e20e72b1a8076d22",
    "transfer": "6a4cb4cb04ea41f10423e3c1656e1e07a960a811b8bbe49fa8f1285d5a84f39d",
}
TREE_ORDER = "530784929f9494c7ca27e22072607903542d8a5008f21e00e6ef5186c71a8334"
NESTED_FREEZE = "49947fb4513f5d7f481b9c7c46208c4e86dde70faf62fbd4c645a6601d55677d"


def save_candidates(folder, groups):
    table = ["section\tcode\ttext\tposition\tvariant\n"]
    for (mode, code), chars in sorted(groups.items()):
        for pos, char in enumerate(chars, 1):
            table.append(f"{mode}\t{code}\t{char}\t{pos}\t0\n")
    folder.mkdir(parents=True)
    data = "".join(table).encode()
    (folder / "dictionary.tsv").write_bytes(data)
    return hashlib.sha256(data).digest()


def continuations(groups):
    by_prefix = defaultdict(set)
    for mode, code in groups:
        for i, next_key in enumerate(code):
            by_prefix[mode, code[:i]].add(next_key)
    return by_prefix


def preferred(name, rows, form, alternate):
    """Keep the input form of the selected C++17 spelling."""
    for source in PRIORITIES.get(name, (name,)):
        key, _, _ = rows[COLUMNS.index(source)].partition(b"\t")
        if key:
            return key.decode("ascii"), alternate if source == "alternate" else form
    return "", form


def one_per_character(tmp, job, lines, alternates):
    # No alternative readings or short codes. All controls get the same
    # public frequency weight, then scalar order for a deterministic tie.
    scope = (job / "scope.tsv").read_text(encoding="utf-8").splitlines()
    digest = hashlib.sha256()
    trees = hashlib.sha256()
    regional = hashlib.sha256()
    controls = {}
    inputs = []
    if len(lines) != len(scope) * STRIDE:
        raise ValueError("incomplete spelling stream")
    for name in ("basic", "sectioned", *TREES, *REGIONAL):
        groups = defaultdict(list)
        for offset, record in enumerate(scope):
            mode, char, region, form, weight = record.split("\t")
            key, actual = preferred(name, lines[offset * STRIDE:(offset + 1) * STRIDE],
                                    form, alternates.get((mode, char), form))
            if name == "inside":
                inputs.append((mode, char, region, actual, weight))
            if key:
                groups[mode, key].append((-int(weight), char))
        controls[name] = {k: [c for _, c in sorted(values)] for k, values in groups.items()}
        sink = regional if name in REGIONAL else trees if name in TREES else digest
        sink.update(save_candidates(tmp / name / job.name, controls[name]))
    # Reserve basic candidate lists and their assisted selections. These
    # assignments come solely from the public control, never the reference.
    basic = controls["basic"]
    assigned = {(mode, c) for (mode, _), chars in basic.items() for c in chars}
    supplement = dict(basic)
    for (mode, key), chars in controls["sectioned"].items():
        if (mode, key) in basic or (key[-1] in "vrsfwlcb" and (mode, key[:-1]) in basic):
            continue
        missing = [c for c in chars if (mode, c) not in assigned]
        if missing:
            supplement[mode, key] = missing
    return (digest.hexdigest(), save_candidates(tmp / "supplement" / job.name, supplement).hex(),
            trees.hexdigest(), regional.hexdigest()), inputs


def compose_streams(compiler, streams, work):
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    payload = "".join(f"{code} {tail} ? 0{' -' * len(code)}\n" for code, tail in streams)
    result = subprocess.check_output([compiler], input=payload.encode("ascii"), env=clean, cwd=work)
    return (line.partition("\t")[0] for line in result.decode("ascii").splitlines())


def origin_payload(evidence, scope, inputs):
    """The regional fallback may borrow a spelling, never the shape being verified."""
    payload = []
    for row, original, selected in zip(evidence.splitlines(), scope, inputs, strict=True):
        *labels, record = row.split("\t")
        if (tuple(original[:3]) != tuple(selected[:3]) or len(labels) != len(ROOT_TRIALS)
                or record.partition(" ")[0] != str(ord(original[3]))):
            raise ValueError("unaligned root origins")
        payload.append(record + "\n")
    return "".join(payload).encode("ascii")


def terminal_evidence(answers, predicted):
    """Compare independent stroke-only completions to the incumbent before opening the reference."""
    counts = dict(agree=0, conflict=0, unresolved=0, recovered=0)
    for prior, key in zip(answers, predicted, strict=True):
        if key == "-":
            continue
        if not key:
            counts["unresolved"] += 1
        elif not prior:
            counts["recovered"] += 1
        else:
            if prior[:-1] != key[:-1]:
                raise ValueError("stroke-only completion changed roots")
            counts["agree" if prior == key else "conflict"] += 1
    return counts


def primary_controls(tmp, job, compiler, inputs, weights, rows, regional, frozen):
    # Same public weights and original glyph in all stages. Never substitute
    # the converted text for the written form when deciding numeral status.
    folder = tmp / ("rules-" + job.name)
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    evidence = (folder / "root-origin.tsv").read_text(encoding="ascii")
    digest = hashlib.sha256(evidence.encode("ascii")).hexdigest()
    if frozen.setdefault("root_origins", digest) != digest:
        raise ValueError("unstable root origins")
    batch = (folder / "primary.txt").read_bytes() + origin_payload(evidence, rows(job / "scope.tsv"), inputs)
    batch += b"".join((folder / (name + ".txt")).read_bytes() for name in READERS)
    output = subprocess.check_output([compiler], input=batch,
                                     env=clean, cwd=folder).decode("ascii").splitlines()
    old, revised, traced, proof, confirmed = zip(*(line.split("\t") for line in output), strict=True)
    end = 4 * len(inputs)
    old, revised, qualified = old[:end], revised[:end], revised[end:end + len(inputs)]
    offset = end + len(inputs)
    if len(confirmed) != offset + len(inputs) * len(READERS):
        raise ValueError("incomplete primary readings")
    readings = {}
    for name in READERS:
        values = readings[name] = confirmed[offset:offset + len(inputs)]
        offset += len(inputs)
        payload = "\n".join(values).encode("ascii")
        (folder / (name + "-direct.txt")).write_bytes(payload)
        digest = hashlib.sha256(payload).hexdigest()
        if frozen.setdefault(name + "_direct", digest) != digest:
            raise ValueError("unstable " + name + " readings")
    original = (codes[0] for codes in rows(job / "codes.tsv"))
    sealed = revised[1::4]
    proof = proof[1:end:4]
    counts = terminal_evidence(sealed, proof)
    (folder / "terminal-evidence.json").write_text(json.dumps(counts), encoding="ascii")
    # Temporary scope-aligned stream. Only the digest and totals leave the work directory.
    payload = "\n".join(proof).encode("ascii")
    (folder / "terminal-proof.txt").write_bytes(payload)
    digest = hashlib.sha256(payload).hexdigest()
    if frozen.setdefault("terminal_proof", digest) != digest:
        raise ValueError("unstable stroke-only evidence")
    # The regional reader already resolves a single primary from public
    # roots. It may fill an abstention but never displace a direct answer.
    backup = {(m, c): k for (m, k), group in regional.items() for c in group}
    canonical = [key or backup.get((m, c), "") for (m, c, *_), key in zip(inputs, sealed, strict=True)]
    # Keep missing direct answers visible even when the comparison falls back.
    stats = Counter("direct" if key else "fallback" if prior else "blank"
                    for key, prior in zip(readings["engine"], canonical, strict=True))
    (folder / "engine.json").write_text(json.dumps(stats), encoding="ascii")
    def selected(column):
        return (key or prior for key, prior in zip(column, canonical, strict=True))
    for column in (original, old[::4], old[1::4], sealed, canonical,
                   selected(revised[2::4]), selected(revised[3::4]), selected(qualified),
                   selected(traced[1:end:4]), selected(confirmed[1:end:4]),
                   *(selected(readings[name]) for name in READERS)):
        pairs = ((m, k, c) for (m, c, *_), k in zip(inputs, column, strict=True))
        yield next(novel_groups((pairs,), weights, set()))


def four_key_controls(tmp, job, compiler, inputs, weights, rows):
    path = tmp / "b2" / ("tree-" + job.name)
    columns = ([], [])
    for (mode, char, *_), values in zip(inputs, rows(path / "visible.tsv"), strict=True):
        for column, value in zip(columns, values, strict=True):
            streams = value.split()
            if len(streams) > 3 or any(len(s) < 4 for s in streams):
                raise ValueError("invalid four-key budget")
            column.extend((mode, char, s) for s in streams)
    for items in columns:
        codes = compose_streams(compiler, ((s, "?") for _, _, s in items), path)
        candidates = ((m, k, c) for (m, c, _), k in zip(items, codes, strict=True))
        yield next(novel_groups((candidates,), weights, set()))


def generate(tmp, job, here, decoder, compiler, python, previous):
    rows = previous["rows"]
    work = tmp / ("rules-" + job.name)
    work.mkdir()
    for path in (decoder / "structure.py", decoder / "root_rules.py", decoder / "visual_order.py", decoder / "roots.py",
                 decoder / "crossing.py", decoder / "embedded.py", decoder / "stroke_data.py",
                 tmp / "inputs/graphicsZhHant.txt", tmp / "inputs/graphicsJa.txt",
                 decoder / "segmentation.py", job / "geometry.py",
                 job / "scope.tsv", job / "shapes.tsv", job / "graphics.txt",
                 tmp / "inputs/Unihan.zip", tmp / "inputs/ids.txt", tmp / "b2/first/decompositions.tsv"):
        shutil.copyfile(path, work / path.name)
    # A shortened component belongs to the written input, not the output
    # of a traditional-to-simplified conversion. Skip ambiguous assignments.
    short = {(m, c): k for m, k, c in previous["b3_shortcuts"](job) if len(k) == 1}
    forms = defaultdict(set)
    for m, c, _, form, _ in rows(work / "scope.tsv"):
        if (m, c) in short:
            forms[m, form].add(short[m, c])
    with (work / "abbreviations.tsv").open("w", encoding="utf-8") as out:
        for (mode, form), codes in sorted(forms.items()):
            if len(codes) == 1:
                print(mode, form, *codes, sep="\t", file=out)
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    features = subprocess.check_output([*python, "root_rules.py"], env=clean, cwd=work)
    emitted = subprocess.check_output([compiler], input=features, env=clean, cwd=work)
    lines = emitted.replace(b"\r\n", b"\n").splitlines(keepends=True)
    alternates = {(m, c): f for m, c, f in rows(work / "alternate.tsv")}
    single, inputs = one_per_character(tmp, job, lines, alternates)
    contracted = [line.partition(b"\t")[0].decode("ascii")
                  for line in lines[COLUMNS.index("contracted")::STRIDE]]
    # Additional context can yield zero or more shapes per glyph. Use the
    # same C++ composer for truncation and completion as the fixed controls.
    extra = list(rows(work / "contexts.tsv"))
    codes = compose_streams(compiler, ((code, tail) for _, _, code, tail in extra), work)
    contextual = {name: [] for name in (*CONTEXT, *LOCAL, *COMPONENTS, *BOUNDED, *MAXIMUM, *RADICALS, "bars")}
    for (index, name, _, _), key in zip(extra, codes, strict=True):
        m, c, *_ = inputs[int(index)]
        contextual[name].append((m, key, c))
    # Keep the seven-column experiment and its frozen order unchanged.
    raw = b"".join(line for i, line in enumerate(lines) if i % STRIDE < len(RULES))
    # Keep every B4 position. Reuse the same independent assignment limits,
    # assist-key exclusions, layer weights and frequency tie breaks as B4.
    ordered = tmp / "b5" / job.name
    ordered.mkdir(parents=True)
    for name in ("features.py", "scope.tsv", "changes.tsv"):
        shutil.copyfile(job / name, ordered / name)
    shutil.copyfile(job / "dictionary.tsv", ordered / "b3.tsv")
    codes = [line.partition(b"\t")[0] for line in raw.splitlines()]
    with (ordered / "codes.tsv").open("wb") as table:
        for start in range(0, len(codes), len(RULES)):
            table.write(b"\t".join(codes[start:start+len(RULES)]) + b"\n")
    ranked = subprocess.check_output([*python, "features.py", "inclusive"], env=clean, cwd=ordered)
    ranked = ranked.replace(b"\r\n", b"\n")
    (ordered / "dictionary.tsv").write_bytes(ranked)
    coverage = json.loads((work / "stroke-coverage.json").read_bytes())
    usage = json.loads((work / "component-usage.json").read_bytes())
    return (raw, int((work / "tested.txt").read_text(encoding="ascii")), ranked, single, inputs,
            contracted, contextual, coverage, usage)


def generated_pairs(content):
    for line in content.decode().splitlines()[1:]:
        mode, key, char, *_ = line.split("\t")
        yield mode, key, char


def native_spellings(scope, codes, tables):
    """B5 direct readings and the one-per-glyph B7/B8 controls, before transfers."""
    for (mode, char, *_), choices in zip(scope, codes, strict=True):
        for key in choices:
            if key:
                yield mode, key, char
    for table in tables:
        next(table)
        for mode, key, char, *_ in table:
            yield mode, key, char


def novel_groups(sources, weights, known):
    """Keep each novel spelling once, before comparing with any reference."""
    for source in sources:
        groups = defaultdict(list)
        for mode, key, char in source:
            if key and (mode, key, char) not in known:
                known.add((mode, key, char))
                groups[mode, key].append((-weights.get((mode, char), 0), char))
        yield {k: [c for _, c in sorted(values)] for k, values in groups.items()}


def spellings(symbols, digits, proposals, primary, weights, contracted):
    codes = {(m, c): k for (m, k), chars in primary.items() for c in chars}
    quick = proposals["quick"](codes, weights)
    by_mode = defaultdict(dict)
    for (m, c), key in codes.items():
        by_mode[m][c] = key
    return (contracted, ((m, k, c) for (m, k), chars in quick.items() for c in chars),
            ((m, k, c) for m, roots in by_mode.items() for k, c in symbols["pairs"](roots, digits)))


def signs(decoder, symbols, digits, kana, modes):
    modules = [runpy.run_path(str(decoder / (name + ".py"))) for name in ("phonetic_symbols", "drawn_symbols")]
    for module in (symbols, *modules):
        module["tests"]()
    for pairs in (kana["extended"](), symbols["compatibility"](digits), *(m["pairs"]() for m in modules)):
        yield ((mode, code, char) for code, char in pairs for mode in modes)


def substitute(sectioned, replacements, weights):
    """Replace exactly one primary reading, including an explicit abstention."""
    choices = {(m, c): k for (m, k), chars in sectioned.items() for c in chars}
    seen = set()
    for m, key, char in replacements:
        if (m, char) in seen or m == "SIMPLIFIED" or (m, char) not in weights:
            raise ValueError("unscoped or repeated stroke replacement")
        seen.add((m, char))
        choices[m, char] = key
    source = ((m, k, c) for (m, c), k in choices.items())
    return next(novel_groups((source,), weights, set()))


def freeze(tmp, output, here, decoder, build, write, python, *, stages=False, blind=False):
    """Run both derivations without a reference reader, including the A2 source."""
    previous = runpy.run_path(str(here / "shortcuts.py"))
    rows = previous["rows"]
    proposals = runpy.run_path(str(decoder / "proposals.py"))
    merge = proposals["union"]
    kana = runpy.run_path(str(decoder / "kana.py"))
    kana["tests"]()
    symbols = runpy.run_path(str(decoder / "symbols.py"))
    digits = dict(enumerate(runpy.run_path(str(decoder / "root_rules.py"))["NUMBERS"].values()))
    read = runpy.run_path(str(here / "b3/evaluate.py"))["read"]
    binary = tmp / ("tree" + (".exe" if os.name == "nt" else ""))
    build(decoder / "hierarchy.cpp", binary)
    compiler = tmp / ("rules" + (".exe" if os.name == "nt" else ""))
    build(here / "b4/compose.cpp", compiler)
    direct = tmp / ("primary" + (".exe" if os.name == "nt" else ""))
    build(here / "primary.cpp", direct)
    names = ("primary", "structural", "ids", "derived") if stages else ("derived",)
    sources = {name: tmp / (name + ".tsv") for name in
               (*names, "integrated", "projected", "nested", "regional", "transfer", "converted", "spelling",
                "contextual", "localized", *SINGLE_KEY_STAGES, "four_key", "priority_source")}
    frozen = {}

    def pin_order(name, folder, candidates):
        digest = save_candidates(folder, candidates).hex()
        if frozen.setdefault(name + "_order", digest) != digest:
            raise ValueError("unstable output conversion: " + name)

    jobs = [tmp / "b4" / attempt for attempt in ("first", "repeat")]
    shutil.copyfile(decoder / "visible.py", tmp / "b2/visible.py")
    with ThreadPoolExecutor(max_workers=2) as pool:
        runs = [pool.submit(generate, tmp, job, here, decoder, compiler, python, previous) for job in jobs]
    for job, future in zip(jobs, runs, strict=True):
        attempt = job.name
        generated = future.result()
        if attempt == "first":
            raw, classified, ranked, single, inputs, contracted, context, coverage, usage = generated
        elif generated != (raw, classified, ranked, single, inputs, contracted, context, coverage, usage):
            raise ValueError("unstable rule output")
        tree = previous["hierarchy"](tmp, job, binary, python, four_keys=True)
        content = {name: previous["structural_source"](job, expand=name != "primary",
                    tree=tree if name in ("ids", "derived") else None, abbreviate=name == "derived")
                   for name in names}
        layer = tmp / "b5" / attempt
        content["integrated"], base_counts = merge(
            content["derived"], rows(job / "scope.tsv"), rows(layer / "codes.tsv"),
            rows(layer / "dictionary.tsv"), rows(tmp / "sectioned" / attempt / "dictionary.tsv"))
        targets = {c for mode, c, *_ in rows(job / "scope.tsv") if mode == "TW_SIMPLIFIED"}
        variants = {c: outputs for c, *outputs in rows(tmp / ("rules-" + attempt) / "conversion.tsv")}
        base_groups = read(layer / "dictionary.tsv")
        groups = proposals["project"](base_groups, variants, targets, kana["pairs"]())
        projected = tmp / "b6" / attempt
        vacant = groups | base_groups
        primary = read(tmp / "inside" / attempt / "dictionary.tsv")
        filled = proposals["fill"](vacant, primary)
        reversible = {a: b for a, b in rows(tmp / ("rules-" + attempt) / "simplified.tsv")
                      if variants.get(a) == [b]}
        common, variant = proposals["transfer"](inputs, primary, reversible)
        transferred = proposals["fill"](proposals["fill"](filled, common), variant)
        paths = proposals["on_existing_paths"](filled, transferred)
        # Fill only unoccupied keys in the second control. Neither run has
        # access to the reference, including which groups were correct.
        pin_order("projection", projected, groups)
        for name, candidates in (("vacant", vacant), ("filled", filled), ("common", common),
                                 ("variant", variant), ("transferred", transferred), ("paths", paths)):
            pin_order(name, tmp / name / attempt, candidates)
        content["projected"], counts = merge(content["integrated"], (), (), rows(projected / "dictionary.tsv"))
        content["nested"], nested_counts = merge(content["projected"], (), (),
            *(rows(tmp / name / attempt / "dictionary.tsv") for name in TREES))
        content["regional"], regional_counts = merge(content["nested"], (), (),
            *(rows(tmp / name / attempt / "dictionary.tsv") for name in REGIONAL))
        content["transfer"], transfer_counts = merge(content["regional"], (), (),
            *(rows(tmp / name / attempt / "dictionary.tsv") for name in ("common", "variant")))
        # Never feed a borrowed code back into conversion. Only B8 and earlier
        # traditional rows (before B9) can supply a traditional input spelling.
        reverse = {c: forms for c, *forms in rows(tmp / ("rules-" + attempt) / "traditional.tsv")}
        native = native_spellings(inputs, rows(layer / "codes.tsv"),
            (rows(tmp / n / attempt / "dictionary.tsv") for n in (*TREES, *REGIONAL)))
        weights = {(m, c): int(weight) for m, c, _, _, weight in inputs}
        controls = primary_controls(tmp, job, direct, inputs, weights, rows, primary, frozen)
        for name, control in zip(DIRECT, controls, strict=True):
            pin_order(name, tmp / name / attempt, control)
        raw_four, visible = four_key_controls(tmp, job, compiler, inputs, weights, rows)
        kept = runpy.run_path(str(decoder / "visible.py"))["preserve"](raw_four, visible)
        for name, control in (("raw_four", raw_four), ("visible", visible), ("kept_four", kept)):
            pin_order(name, tmp / name / attempt, control)
        converted = proposals["convert"](weights, generated_pairs(content["regional"]), native,
                                         variants, reverse, set(generated_pairs(content["transfer"])))

        def guarded_paths(reserved, expanded, single):
            safe = proposals["on_existing_paths"](reserved, expanded)
            # New multi-candidate keys may introduce selection gestures.
            return {k: v for k, v in safe.items() if k in reserved or len(v) == 1} if single else safe

        def extend(stage, families, offers, base, reserved):
            expanded = reserved
            for name, candidates in zip(families, offers, strict=True):
                pin_order(name, tmp / name / attempt, candidates)
                expanded = proposals["fill"](expanded, candidates)
            safe = guarded_paths(reserved, expanded, stage in SINGLE_KEY_STAGES)
            pin_order(stage, tmp / stage / attempt, safe)
            content[stage], totals = merge(content[base], (), (),
                *(rows(tmp / name / attempt / "dictionary.tsv") for name in families))
            return safe, totals

        safe, converted_counts = extend("converted", CONVERSIONS, converted, "transfer", paths)
        reduced = ((m, key, c) for (m, c, *_), key in zip(inputs, contracted, strict=True))
        seen = set(generated_pairs(content["converted"]))
        offers = spellings(symbols, digits, proposals, primary, weights, reduced)
        safe, spelling_counts = extend("spelling", SPELLINGS, novel_groups(offers, weights, seen), "converted", safe)
        def additions(names):
            return novel_groups((context[name] for name in names), weights, seen)

        safe, context_counts = extend("contextual", CONTEXT, additions(CONTEXT), "spelling", safe)
        safe, local_counts = extend("localized", LOCAL, additions(LOCAL), "contextual", safe)
        pin_order("bars", tmp / "bars" / attempt, next(novel_groups((context["bars"],), weights, seen.copy())))
        safe, component_counts = extend("components", COMPONENTS, additions(COMPONENTS), "localized", safe)

        def native_sources():
            # Do not propagate earlier transfers. The regional union predates
            # borrowing, and context contains only direct shape readings.
            yield from generated_pairs(content["regional"])
            for name in (*CONTEXT, *LOCAL, *COMPONENTS, *BOUNDED):
                yield from context[name]

        same, directed = proposals["written_forms"](inputs, native_sources(), variants, reverse)
        additions_by_form = novel_groups((*(context[k] for k in BOUNDED), same, directed), weights, seen)
        ranked_forms, propagation_counts = extend("propagation", PROPAGATION, additions_by_form, "components", safe)

        # A control only. Keep all source rows available to the A2 linker.
        def readings(*names):
            for name in names:
                yield from generated_pairs((tmp / name / attempt / "dictionary.tsv").read_bytes())

        # Retain the preferred direct spelling, assigned shortcuts and
        # non-scope outputs (including punctuation and kana). Additional
        # readings need agreement across distinct derivation paths.
        required = previous["b3_shortcuts"](job)
        required.update(readings("inside"))
        required.update((m, k, c) for (m, k), chars in ranked_forms.items()
                        for c in chars if (m, c) not in weights)
        local_strokes = (p for name in LOCAL for p in context[name])
        evidence = proposals["corroborate"](ranked_forms, required, (
            readings("basic"), readings(*TREES), readings("sectioned"), local_strokes))
        pin_order("evidence", tmp / "evidence" / attempt, evidence)

        # A free menu can change selections. Keep it separate from the
        # protected candidate lists, and never use it as a lookup image.
        sign_groups = signs(decoder, symbols, digits, kana, sorted(base_counts))
        additions = list(novel_groups(sign_groups, weights, seen))
        guarded, glyph_counts = extend("glyphs", GLYPHS, additions, "propagation", ranked_forms)
        def append_menu(name, base, groups):
            menus = dict(base)
            for group in groups:
                for key, chars in group.items():
                    menus[key] = menus.get(key, []) + chars
            pin_order(name, tmp / name / attempt, menus)
            return menus

        append_menu("menus", ranked_forms, additions)

        extra = novel_groups((context[name] for name in MAXIMUM), weights, seen)
        largest, largest_counts = extend("largest", MAXIMUM, extra, "glyphs", guarded)
        # Only the frozen, position-preserving control supplies additional
        # explanations. Unmatched rows cannot become approved exceptions.
        content["four_key"], four_counts = merge(content["largest"], (), (),
                                                   rows(tmp / "kept_four" / attempt / "dictionary.tsv"))
        content["priority_source"], priority_counts = proposals["primary_first"](
            rows(tmp / "canonical" / attempt / "dictionary.tsv"), content["four_key"])
        # Probe ambiguous radical names separately. Do not add guesses to
        # the production source or to the compatibility exception budget.
        alternatives = list(novel_groups((context[name] for name in RADICALS), weights, seen))
        for name, group in zip(RADICALS, alternatives, strict=True):
            pin_order(name, tmp / name / attempt, group)
        all_radicals = append_menu("radicals", largest, alternatives)
        # The unrestricted experiment may exceed an A2 section. Preserve all
        # of it for the order audit. Time only the interaction-safe variant.
        pin_order("radical_paths", tmp / "radical_paths" / attempt,
                  guarded_paths(largest, all_radicals, single=True))
        # Separate control without any protection for prior readings. This
        # makes regressions visible even if the cumulative union gains hits.
        sectioned = read(tmp / "sectioned" / attempt / "dictionary.tsv")
        pin_order("substitution", tmp / "substitution" / attempt,
                  substitute(sectioned, context["native_sections"], weights))
        for name, path in sources.items():
            if attempt == "first":
                path.write_bytes(content[name])
                frozen[name] = hashlib.sha256(content[name]).hexdigest()
            elif content[name] != path.read_bytes():
                raise ValueError("unstable " + name + " readings")
    frozen["tree_order"] = single[2]
    frozen["regional_order"] = single[3]
    write(output / "derived-freeze.json", frozen)
    write(output / "nested.json", nested_counts)
    write(output / "regional.json", regional_counts)
    write(output / "transfer.json", transfer_counts)
    write(output / "converted.json", converted_counts)
    write(output / "spelling.json", spelling_counts)
    write(output / "contextual.json", context_counts)
    write(output / "localized.json", local_counts)
    write(output / "components.json", component_counts)
    write(output / "propagation.json", propagation_counts)
    write(output / "glyphs.json", glyph_counts)
    write(output / "largest.json", largest_counts)
    write(output / "four_key.json", four_counts)
    write(output / "priority_source.json", priority_counts)
    write(output / "component-usage.json", usage)
    proof = json.loads((tmp / "rules-first/terminal-evidence.json").read_bytes())
    if sum(proof.values()) != sum(group["terminal_glyph"] + group["terminal_root"] for group in coverage.values()):
        raise ValueError("missing terminal evidence")
    write(output / "terminal-evidence.json", proof)
    write(output / "engine.json", json.loads((tmp / "rules-first/engine.json").read_bytes()))
    write(output / "stroke-coverage.json", coverage)
    write(output / "proposals.json", base_counts)
    write(output / "projected.json", counts)
    if frozen["derived"] != BASE:
        raise ValueError("changed baseline rules")
    sha = hashlib.sha256(raw).hexdigest()
    ordered_sha = hashlib.sha256(ranked).hexdigest()
    write(output / "rules-freeze.json", {"codes_sha256": sha, "columns": RULES, "ranked_sha256": ordered_sha,
                                         "single_sha256": single[0], "supplement_sha256": single[1]})
    features = raw.decode("ascii").splitlines()
    for count, expected in ((3, FROZEN), (4, VISUAL_FREEZE)):
        previous_rows = (line for i, line in enumerate(raw.splitlines(keepends=True)) if i % len(RULES) < count)
        if hashlib.sha256(b"".join(previous_rows)).hexdigest() != expected:
            raise ValueError("unexpected change to preceding rule families")
    scope = list(rows(tmp / "b4/first/scope.tsv"))
    if len(features) != len(scope) * len(RULES):
        raise ValueError("incomplete root hypotheses")
    if not blind and (sha != ORDER_FREEZE or ordered_sha != RANK_FREEZE or
                      any(frozen[k] != expected for k, expected in TRANSFER_FREEZE.items()) or
                      single != (SINGLE_FREEZE, SUPPLEMENT_FREEZE, TREE_ORDER, REGIONAL_ORDER) or
                      frozen["regional"] != REGIONAL_FREEZE or frozen["filled_order"] != FILLED_ORDER or
                      frozen["nested"] != NESTED_FREEZE or frozen["integrated"] != INTEGRATED_FREEZE or
                      frozen["projected"] != PROJECTED_FREEZE or frozen["projection_order"] != PROJECTION_FREEZE or
                      frozen["vacant_order"] != VACANT_FREEZE):
        raise ValueError("run reference-free rules first and verify the frozen hash")
    return sources, features, scope, classified, base_counts


def shortcut_controls(tmp, attempt, decoder, previous, evaluation, known, ranked, scores):
    rows = previous["rows"]
    variants = dict(rows(tmp / ("rules-" + attempt) / "simplified.tsv"))
    basic = evaluation["read"](tmp / "basic" / attempt / "dictionary.tsv")
    primary = {(m, c): k for m, k, c in evaluation["pairs"](basic)}
    choices = runpy.run_path(str(decoder / "proposals.py"))["two_keys"](primary, variants)
    assist = "vrsfwlcb"
    claimed = {(m, c) for m, _, c in previous["b3_shortcuts"](tmp / "b4" / attempt)}
    out = {}
    for family, proposals in choices.items():
        # Both proposals and their assignments must be independent of the
        # original dictionary, including whether an assist is occupied.
        novel = out[family] = proposals - known
        viable = set()
        for mode, key, char in novel:
            if scores[mode, char][0] == 0 or (mode, char) in claimed or (mode, key) in ranked:
                continue
            if key[-1] in assist and len(ranked.get((mode, key[0]), ())) > 1 + assist.index(key[-1]):
                continue
            viable.add((mode, key, char))
        first = previous["frequency_first"](viable, scores)
        used = set()
        selected = out[family + "_assigned"] = set()
        for mode, key, char in sorted(first):
            if (mode, char) not in used:
                used.add((mode, char))
                selected.add((mode, key, char))
    return out


def primary_stats(output):
    counts = json.loads((output / "terminal-evidence.json").read_bytes())
    engine = json.loads((output / "engine.json").read_bytes())
    return ({"terminal_" + k: v for k, v in counts.items()} |
            {"engine_" + k: engine.get(k, 0) for k in ("direct", "fallback", "blank")})


def stream_change(original, revised):
    """Classify observable changes to the complete root keys, before truncation."""
    if original == revised:
        return "unchanged_keys"
    if "?" in original or "?" in revised:
        return "incomplete"
    if len(original) != len(revised):
        return "shorter" if len(original) > len(revised) else "longer"
    return "reordered_keys" if sorted(original) == sorted(revised) else "different_keys"


def direct_pairs(tmp, name, scope):
    raw = (tmp / f"rules-first/{name}-direct.txt").read_text(encoding="ascii").split("\n")
    return {(m, key, c) for (m, c, *_), key in zip(scope, raw, strict=True) if key}


def lesson_checks(here, direct, output, write):
    """Check public examples only after freezing. No lookup or backup readings."""
    lesson = runpy.run_path(str(here / "structure_contract.py"))
    examples, checks = {}, {}
    for name, group in LESSONS.items():
        examples.update(lesson[group])
        label = "section" if name == "engine" else name
        missed = [c for c, key in examples.items() if ("TRADITIONAL", key, c) not in direct[name]]
        checks[label + "_examples"] = len(examples) - len(missed)
    # Only public lesson characters, before opening a reference. Never
    # expose a code or an arbitrary production row from the comparison.
    write(output / "lesson-checks.json", {"tested": len(examples), "missed": missed})
    return checks


def audit(tmp, output, here, decoder, build, reader, write, python):
    """Only frozen engine outputs. No compatibility patch, host simulation or timings."""
    sources, _, scope, *_ = freeze(tmp, output, here, decoder, build, write, python)
    evaluation = runpy.run_path(str(here / "b3/evaluate.py"))
    gap = runpy.run_path(str(here / "gap_audit.py"))
    read = evaluation["read"]
    canonical = read(tmp / "canonical/first/dictionary.tsv")
    tables = {"source": read(sources["priority_source"]), "canonical": canonical}
    tables.update((name, read(tmp / name / "first/dictionary.tsv")) for name in PRIMARY_TRIALS)
    # Score both methods on exactly the same written forms, without filling
    # stroke-only abstentions from the primary. Preserve empty final rows.
    proof = (tmp / "rules-first/terminal-proof.txt").read_text(encoding="ascii").split("\n")
    shape = {(m, key, c) for (m, c, *_), key in zip(scope, proof, strict=True) if key not in ("", "-")}
    covered = evaluation["chars"](shape)
    prior = {(m, key, c) for m, key, c in evaluation["pairs"](canonical) if (m, c) in covered}
    pairs = evaluation["pairs"]
    proposed = pairs(tables["source"])
    direct, assisted, changes = {}, {}, {}
    records = (tmp / "rules-first/primary.txt").read_text(encoding="ascii").splitlines()[1::4]
    previous = records
    for name in READERS:
        direct[name] = direct_pairs(tmp, name, scope)
        selected = pairs(tables[name])
        assisted[name] = selected - direct[name]
        if not direct[name] <= selected or not assisted[name] <= pairs(canonical):
            raise ValueError("engine fallback displaced a direct answer")
        streams = (tmp / f"rules-first/{name}.txt").read_text(encoding="ascii").splitlines()
        changes[name] = {}
        for (m, c, _, form, _), earlier, stream in zip(scope, previous, streams, strict=True):
            original, keys, *_ = earlier.split()
            written, new_keys, *_ = stream.split()
            if original != written or written != str(ord(form)):
                raise ValueError("unaligned engine input")
            changes[name][m, c] = stream_change(keys, new_keys)
        previous = streams
    checks = lesson_checks(here, direct, output, write)
    novel = shape - proposed
    # Attribute each change from the generated features before reading the old table.
    baseline, current, confirmed = ({(m, c): k for m, k, c in pairs(tables[name])}
                                    for name in ("canonical", "traced", "confirmed"))
    origins = {}
    for (m, c, *_), record in zip(scope, records, strict=True):
        fields = record.split()
        if len(fields) > 6:
            override = fields[4] == "l" and fields[6] in ("o", "j", "x")
            origins[m, c] = ("hook_to_" + fields[6]) if override else "raw_stroke"
    reference = read(reader(tmp))
    truth = pairs(reference)
    write(output / "terminal-changes.json", gap["by_origin"](baseline, current, truth, origins))
    write(output / "confirmed-changes.json", gap["by_origin"](current, confirmed, truth, origins))
    result = dict(repeatable=1, **primary_stats(output), **checks,
                  shape_answers=len(shape), shape_hits=len(shape & truth),
                  shape_outside=len(novel), shape_beyond_source=len(novel & truth),
                  shape_baseline_hits=len(prior & truth), shape_new_hits=len((shape - prior) & truth),
                  shape_lost_hits=len((prior - shape) & truth))
    previous_reader = dict(zip(READERS, ("canonical", *READERS[:-1]), strict=True))
    for name, table in tables.items():
        prior_table = tables[previous_reader.get(name, "canonical")]
        stats = gap["fidelity"](evaluation["stat"], reference, prior_table, table)
        result.update({name + "_" + k: v for k, v in stats.items()})
        if name in PRIMARY_TRIALS:
            added = pairs(table) - proposed
            result[name + "_outside"] = len(added)
            result[name + "_beyond_source"] = len(added & truth)
    # Pair gains and losses can describe the same character twice. Keep
    # those cases visible and never add the trial candidates to the A2 input.
    combined = proposed.copy()
    han = runpy.run_path(str(here / "han.py"))["HAN"]

    def han_rows(rows):
        return {(mode, char, key) for mode, key, char in rows if han.fullmatch(char)}

    shipped_han = han_rows(truth)
    coverage = {}
    for name in READERS:
        entries = pairs(tables[name])
        decisions = {(m, c): k for m, k, c in entries}
        changed = gap["by_origin"](baseline, decisions, truth, changes[name])
        write(output / (name + "-changes.json"), changed)
        baseline = decisions
        both = sum(group["both"] for group in changed.values())
        result[name + "_direct_hits"] = len(direct[name] & truth)
        result[name + "_fallback_hits"] = len(assisted[name] & truth)
        result[name + "_both_valid"] = both
        result[name + "_gain_only"] = result[name + "_new_hits"] - both
        result[name + "_loss_only"] = result[name + "_lost_hits"] - both
        combined.update(entries)
        result[name + "_union_hit"] = len(combined & truth)
        result[name + "_union_missing"] = len(truth - combined)
        result[name + "_union_extra"] = len(combined - truth)
        # One matching spelling and a complete set of spellings are distinct.
        coverage[name] = gap["han_fidelity"](han_rows(entries), han_rows(combined), shipped_han)
    write(output / "reader-coverage.json", coverage)
    gaps = gap["gap_groups"](combined, truth, han.fullmatch)
    missing = gaps["missing_targets"]
    if (gaps["total"] != result[READERS[-1] + "_union_missing"]
            or missing.get("only", 0) + missing.get("multiple", 0) != coverage[READERS[-1]]["by_mode"]["missed"]):
        raise ValueError("inconsistent reader gap counts")
    write(output / "reader-gaps.json", gaps)
    return result


def measure(tmp, output, here, decoder, build, reader, write, python):
    sources, features, scope, classified, counts = freeze(
        tmp, output, here, decoder, build, write, python, blind=reader is None)
    first = tmp / "b4/first"
    result = {"repeatable": 1, "reference_free": int(reader is None), "tail_classes": classified,
              "integrated_rows": sum(counts.values()), "largest_mode": max(counts.values())}
    result.update(primary_stats(output))
    result.update(lesson_checks(here, {name: direct_pairs(tmp, name, scope) for name in READERS}, output, write))
    evaluation = runpy.run_path(str(here / "b3/evaluate.py"))
    old = evaluation["read"](first / "dictionary.tsv")
    new = evaluation["read"](tmp / "b5/first/dictionary.tsv")
    projected = evaluation["read"](tmp / "b6/first/dictionary.tsv")
    vacant = evaluation["read"](tmp / "vacant/first/dictionary.tsv")
    if vacant != projected | new:
        raise ValueError("vacant-key control changed an existing list")
    filled = evaluation["read"](tmp / "filled/first/dictionary.tsv")
    transferred = evaluation["read"](tmp / "transferred/first/dictionary.tsv")
    paths = evaluation["read"](tmp / "paths/first/dictionary.tsv")
    converted = evaluation["read"](tmp / "converted/first/dictionary.tsv")
    spelling = evaluation["read"](tmp / "spelling/first/dictionary.tsv")
    contextual = evaluation["read"](tmp / "contextual/first/dictionary.tsv")
    localized = evaluation["read"](tmp / "localized/first/dictionary.tsv")
    components = evaluation["read"](tmp / "components/first/dictionary.tsv")
    propagation = evaluation["read"](tmp / "propagation/first/dictionary.tsv")
    glyphs = evaluation["read"](tmp / "glyphs/first/dictionary.tsv")
    largest = evaluation["read"](tmp / "largest/first/dictionary.tsv")
    raw_four, visible = (evaluation["read"](tmp / name / "first/dictionary.tsv")
                         for name in ("raw_four", "visible"))
    before_four, after_four = map(evaluation["pairs"], (raw_four, visible))
    kept = evaluation["read"](tmp / "kept_four/first/dictionary.tsv")
    retained = evaluation["pairs"](kept)
    if (any(kept.get(k) != v for k, v in raw_four.items())
            or any(len(kept[k]) != 1 for k in kept.keys() - raw_four.keys())
            or not (retained - before_four) <= after_four):
        raise ValueError("changed four-key menu or added unsupported keys")
    for name, keys in (("raw_four", before_four), ("visible", after_four), ("kept_four", retained)):
        budgets = Counter((m, c) for m, key, c in keys if len(key) == 4)
        if not budgets or max(budgets.values()) > 3 or sum(budgets.values()) != len(keys):
            raise ValueError("invalid four-key result")
        result[name + "_pairs"] = len(keys)
        result[name + "_targets"] = len(budgets)
    result["visible_added"] = len(after_four - before_four)
    result["visible_removed"] = len(before_four - after_four)
    radicals = evaluation["read"](tmp / "radicals/first/dictionary.tsv")
    paths_control = evaluation["read"](tmp / "radical_paths/first/dictionary.tsv")
    section_sizes = Counter()
    for (mode, _), chars in radicals.items():
        section_sizes[mode] += len(chars)
    write(output / "radical-sections.json", section_sizes)
    result["radicals_largest_section"] = max(section_sizes.values())
    menus = evaluation["read"](tmp / "menus/first/dictionary.tsv")
    evidence = evaluation["read"](tmp / "evidence/first/dictionary.tsv")
    for key, chars in evidence.items():
        if chars != [c for c in propagation.get(key, ()) if c in chars]:
            raise ValueError("corroboration added or reordered candidates")
    result["evidence_pairs"] = sum(map(len, evidence.values()))
    result["evidence_keys"] = len(evidence)
    result["evidence_removed"] = sum(map(len, propagation.values())) - result["evidence_pairs"]
    substitution = evaluation["read"](tmp / "substitution/first/dictionary.tsv")
    for label, base, candidate in (("filled", vacant, filled), ("transferred", filled, transferred),
                                    ("paths", filled, paths), ("converted", paths, converted),
                                    ("spelling", converted, spelling), ("contextual", spelling, contextual),
                                    ("localized", contextual, localized), ("components", localized, components),
                                    ("propagation", components, propagation), ("glyphs", propagation, glyphs),
                                    ("largest", glyphs, largest), ("radical_paths", largest, paths_control)):
        extra = candidate.keys() - base.keys()
        if any(candidate.get(k) != v for k, v in base.items()):
            raise ValueError("replaced an existing candidate")
        if any(k[-1] in "vrsfwlcb" and (m, k[:-1]) in candidate for m, k in extra):
            raise ValueError("shadowed a selection key")
        result[label + "_new_keys"] = len(extra)
        before, after = continuations(base), continuations(candidate)
        if label in ("paths", "converted", "spelling", "contextual", "localized", "radical_paths",
                     *SINGLE_KEY_STAGES) and before != after:
            raise ValueError("continuation changed")
        result[label + "_changed_prefixes"] = sum(after[k] != v for k, v in before.items())
        result[label + "_new_prefixes"] = len(after.keys() - before.keys())
        result[label + "_extendable_leaves"] = len((after.keys() - before.keys()) & base.keys())
    result["existing_preserved"] = 1
    if not all(projected.get(key, [])[:len(seq)] == seq for key, seq in new.items()):
        raise ValueError("output conversion changed earlier positions")
    result["b5_preserved"] = 1
    added = evaluation["pairs"](projected) - evaluation["pairs"](new)
    result["kana_proposed"] = sum(k.endswith((",", ".")) for _, k, _ in added)
    result["conversion_proposed"] = len(added) - result["kana_proposed"]
    prev, later = continuations(new), continuations(projected)
    result["projected_changed_prefixes"] = sum(later[k] != v for k, v in prev.items())
    result["projected_new_keys"] = len(projected.keys() - new.keys())
    basic, sectioned, supplement = (evaluation["read"](tmp / name / "first/dictionary.tsv")
                                    for name in ("basic", "sectioned", "supplement"))
    trees = {name: evaluation["read"](tmp / name / "first/dictionary.tsv") for name in (*TREES, *REGIONAL)}
    singles = {name: evaluation["read"](tmp / name / "first/dictionary.tsv") for name in DIRECT}
    for table in (basic, sectioned, supplement, substitution, *trees.values(), *singles.values()):
        pairs = evaluation["pairs"](table)
        if len(pairs) != len(evaluation["chars"](pairs)):
            raise ValueError("multiple codes in single-reading control")
    result["single_reading"] = 1
    for name, table in singles.items():
        result[name + "_readings"] = sum(map(len, table.values()))
    projected_pairs = evaluation["pairs"](evaluation["read"](sources["projected"]))
    nested = evaluation["pairs"](evaluation["read"](sources["nested"]))
    result["nested_proposed"] = len(nested)
    regional = evaluation["pairs"](evaluation["read"](sources["regional"]))
    result["regional_proposed"] = len(regional)
    if not evaluation["pairs"](basic) <= evaluation["pairs"](trees["recovered"]):
        raise ValueError("recovery discarded a usable primary")
    if nested != projected_pairs.union(*(evaluation["pairs"](trees[name]) for name in TREES)):
        raise ValueError("inconsistent structural proposals")
    if regional != nested.union(*(evaluation["pairs"](trees[name]) for name in REGIONAL)):
        raise ValueError("inconsistent regional proposals")
    transfers = {name: evaluation["pairs"](evaluation["read"](tmp / name / "first/dictionary.tsv"))
                 for name in ("common", "variant")}
    transfer = evaluation["pairs"](evaluation["read"](sources["transfer"]))
    if transfer != regional.union(*transfers.values()):
        raise ValueError("inconsistent shape transfers")
    result["transfer_proposed"] = len(transfer)

    def check_family(stage, names, prior, base, candidate):
        families = {name: evaluation["pairs"](evaluation["read"](tmp / name / "first/dictionary.tsv"))
                    for name in names}
        all_pairs = evaluation["pairs"](evaluation["read"](sources[stage]))
        novel = all_pairs - prior
        if all_pairs != prior.union(*families.values()) or sum(map(len, families.values())) != len(novel):
            raise ValueError("inconsistent or repeated readings: " + stage)
        if not (evaluation["pairs"](candidate) - evaluation["pairs"](base)) <= novel:
            raise ValueError("promoted an earlier proposal: " + stage)
        result[stage + "_proposed"] = len(all_pairs)
        return all_pairs, families

    combined, conversions = check_family("converted", CONVERSIONS, transfer, paths, converted)
    final, spellings_added = check_family("spelling", SPELLINGS, combined, converted, spelling)
    resolved, contexts = check_family("contextual", CONTEXT, final, spelling, contextual)
    local, locales = check_family("localized", LOCAL, resolved, contextual, localized)
    reused, donors = check_family("components", COMPONENTS, local, localized, components)
    propagated, forms = check_family("propagation", PROPAGATION, reused, components, propagation)
    with_glyphs, signs_added = check_family("glyphs", GLYPHS, propagated, propagation, glyphs)
    with_largest, selected = check_family("largest", MAXIMUM, with_glyphs, glyphs, largest)
    with_four = evaluation["pairs"](evaluation["read"](sources["four_key"]))
    if with_four != with_largest | retained:
        raise ValueError("unverified four-key union")
    result["four_key_proposed"] = len(with_four)
    main = evaluation["pairs"](singles["canonical"])
    sealed = evaluation["pairs"](singles["sealed"])
    if not sealed <= main or not (main - sealed) <= evaluation["pairs"](trees["inside"]):
        raise ValueError("invalid regional fallback")
    priority_source = set(generated_pairs(sources["priority_source"].read_bytes()))
    if priority_source != with_four | main:
        raise ValueError("canonical reading displaced a prior derivation")
    result["priority_source_proposed"] = len(priority_source)
    # Compare each single-reading decision to B24, without adding its guesses
    # to the A2 source. A gain in a union cannot compensate for a lost primary.
    for name in PRIMARY_TRIALS:
        decision = evaluation["pairs"](singles[name])
        if not evaluation["chars"](main) <= evaluation["chars"](decision):
            raise ValueError("missing prior primary reading")
        result[name + "_source_proposed"] = len(priority_source | decision)
    variants = {name: evaluation["pairs"](evaluation["read"](tmp / name / "first/dictionary.tsv"))
                for name in RADICALS}
    extra = set().union(*variants.values())
    if (extra & with_largest or len(extra) != sum(map(len, variants.values()))
            or evaluation["pairs"](radicals) != evaluation["pairs"](largest) | extra
            or any(radicals.get(k, [])[:len(v)] != v for k, v in largest.items())):
        raise ValueError("radical control changed existing proposals or order")
    result["radicals_novel"] = len(extra)
    for key in paths_control.keys() - largest.keys():
        if len(paths_control[key]) != 1 or paths_control[key] != radicals[key]:
            raise ValueError("unexpected candidate on existing path")
    if (evaluation["pairs"](menus) != evaluation["pairs"](propagation) | (with_glyphs - propagated)
            or any(menus.get(k, [])[:len(v)] != v for k, v in propagation.items())):
        raise ValueError("symbol menu removed a prior candidate or changed order")
    usage = json.loads((output / "component-usage.json").read_bytes())
    for name in (*COMPONENTS, *BOUNDED, "maximal_inner", "regional_inner"):
        counts = usage.get(name, {})
        result[name + "_components"] = len(counts)
        result[name + "_applications"] = sum(counts.values())
    bars = evaluation["pairs"](evaluation["read"](tmp / "bars/first/dictionary.tsv"))
    if bars & local:
        raise ValueError("bar readings duplicate an earlier proposal")
    result["bars_novel"] = len(bars)
    changed = evaluation["pairs"](sectioned) ^ evaluation["pairs"](substitution)
    if any(m == "SIMPLIFIED" for m, _, _ in changed | (local - resolved)):
        raise ValueError("regional strokes leaked to simplified mode")
    result["substitution_changed"] = len(evaluation["chars"](changed))
    for region, counts in json.loads((output / "stroke-coverage.json").read_bytes()).items():
        result.update({"strokes_" + region + "_" + k: n for k, n in counts.items()})
    if not all(supplement.get(key) == seq for key, seq in basic.items()):
        raise ValueError("reserved basic group changed")
    result["basic_preserved"] = 1
    before, after = continuations(basic), continuations(supplement)
    if any(not keys <= after[prefix] for prefix, keys in before.items()):
        raise ValueError("lost a basic next key")
    result["basic_prefixes"] = len(before)
    result["changed_prefixes"] = sum(keys != after[prefix] for prefix, keys in before.items())
    result["new_prefixes"] = len(after.keys() - before.keys())
    result["extendable_leaves"] = len((after.keys() - before.keys()) & basic.keys())
    if not all(new.get(key, [])[:len(seq)] == seq for key, seq in old.items()):
        raise ValueError("lost a B4 candidate position")
    result["b4_preserved"] = 1
    previous = runpy.run_path(str(here / "shortcuts.py"))
    original = previous["structural_source"](first, expand=False)
    if evaluation["pairs"](singles["initial"]) != set(generated_pairs(original)):
        raise ValueError("baseline differs from original B4 primary")
    integrated = evaluation["pairs"](evaluation["read"](sources["integrated"]))
    scores = {(m, c): (-int(freq), ord(c)) for m, c, _, _, freq in scope}
    args = decoder, previous, evaluation, integrated, new, scores
    two = shortcut_controls(tmp, "first", *args)
    if two != shortcut_controls(tmp, "repeat", *args):
        raise ValueError("unstable two-letter readings")
    digest = hashlib.sha256()
    for family, pairs in sorted(two.items()):
        digest.update((family + "\n").encode())
        digest.update("".join("\t".join(row) + "\n" for row in sorted(pairs)).encode())
        result[family + "_proposed"] = len(pairs)
    write(output / "two-letter-freeze.json", {"sha256": digest.hexdigest()})
    if reader is None:
        return result
    if digest.hexdigest() != SHORT_FREEZE:
        raise ValueError("run blind two-letter controls before comparison")
    current = evaluation["pairs"](evaluation["read"](sources["derived"]))
    branches = {}
    for i, rule in enumerate(RULES):
        choices = (line.partition("\t")[0] for line in features[i::len(RULES)])
        branches[rule] = {(m, code, c) for (m, c, *_), code in zip(scope, choices, strict=True) if code}
    branches["alternative"] = branches.pop("alternative1") | branches.pop("alternative2")

    reference = evaluation["read"](reader(tmp))
    truth = evaluation["pairs"](reference)
    result["bars_hit"] = len(bars & truth)
    first_choice = {key: seq[0] for key, seq in reference.items()}
    result["integrated_matches"] = len(integrated & truth)
    additions = projected_pairs - integrated
    if additions != added - integrated:
        raise ValueError("inconsistent projected proposals")
    seen = projected_pairs.copy()
    tree_pairs = {name: evaluation["pairs"](group) for name, group in trees.items()}
    for stage, family in (("regional", tree_pairs), ("transfer", transfers), ("converted", conversions),
                          ("spelling", spellings_added), ("contextual", contexts), ("localized", locales),
                          ("components", donors), ("propagation", forms), ("glyphs", signs_added),
                          ("largest", selected)):
        by_mode = {}
        for name, pairs in family.items():
            novel = pairs - seen
            result[name + "_novel"] = len(novel)
            result[name + "_hit"] = len(novel & truth)
            if name not in TREES:
                by_mode[name] = {key: dict(Counter(m for m, _, _ in group))
                                 for key, group in (("proposed", novel), ("matched", novel & truth))}
            seen.update(novel)
        by_mode["remaining"] = dict(Counter(m for m, _, _ in truth - seen))
        write(output / (stage + "-steps.json"), by_mode)
    for family, pairs in (("kana", {p for p in additions if p[1].endswith((",", "."))}),
                          ("conversion", {p for p in additions if p[1].isalpha()})):
        result[family + "_novel"] = len(pairs)
        result[family + "_hit"] = len(pairs & truth)
        result[family + "_contains_first"] = sum(first_choice.get((m, k)) == c for m, k, c in pairs)
        keys = {(m, k) for m, k, _ in pairs}
        result[family + "_correct_top"] = sum(projected[k][0] == first_choice.get(k) for k in keys)
        result[family + "_correct_lists"] = sum(projected[k] == reference.get(k) for k in keys)
    for family, pairs in two.items():
        result[family + "_matched"] = len(pairs & truth)
        result[family + "_extra"] = len(pairs - truth)
        result[family + "_contains_first"] = sum(first_choice.get((m, k)) == c for m, k, c in pairs)
    # Change one factor at a time, reusing only predictions frozen above.
    if branches["roots"] != evaluation["pairs"](basic):
        raise ValueError("single reading baseline does not equal the basic branch")
    steps = {}
    prior = branches["roots"]
    for name, proposed in (("ending", branches["ending"]), ("sections", evaluation["pairs"](sectioned))):
        steps[name] = {"new_hits": len((proposed - prior) & truth),
                       "lost_hits": len((prior - proposed) & truth),
                       "hits": len(proposed & truth)}
        result.update({"step_" + name + "_" + k: v for k, v in steps[name].items()})
        prior = proposed
    write(output / "single-steps.json", steps)
    estimates = {}
    tree_steps = []
    for family in (TREES, REGIONAL):
        prior = basic
        for name in family:
            tree_steps.append((name, trees[name], prior))
            prior = trees[name]
    for name, predictions, baseline in (("b4", old, old), ("b5", new, old), ("b6", projected, new),
                                        ("vacant", vacant, new),
                                        ("filled", filled, vacant), ("priority", trees["inside"], basic),
                                        ("transferred", transferred, filled),
                                        ("paths", paths, filled),
                                        ("converted", converted, paths),
                                        ("spelling", spelling, converted),
                                        ("contextual", contextual, spelling),
                                        ("localized", localized, contextual), ("components", components, localized),
                                        ("propagation", propagation, components),
                                        ("glyphs", glyphs, propagation), ("largest", largest, glyphs), ("menus", menus, propagation),
                                        ("radicals", radicals, largest),
                                        ("radical_paths", paths_control, largest),
                                        ("raw_four", raw_four, raw_four), ("visible", visible, raw_four),
                                        ("kept_four", kept, raw_four),
                                        ("evidence", evidence, propagation),
                                        ("substitution", substitution, sectioned),
                                        ("basic", basic, basic), ("sectioned", sectioned, basic),
                                        ("supplement", supplement, basic), *tree_steps,
                                        *((name, singles[name], singles[prior]) for name, prior
                                          in zip(DIRECT, ("initial", "initial", "completed", "angled",
                                                         "sealed", *("canonical" for _ in PRIMARY_TRIALS)), strict=True))):
        scores = evaluation["stat"](reference, baseline, predictions)
        scores["extra_keys"] = len(predictions.keys() - reference.keys())
        estimates[name] = scores
        result.update({name + "_ranked_" + k: v for k, v in scores.items()})
    write(output / "rules-order.json", estimates)
    before, after = map(evaluation["pairs"], (sectioned, substitution))
    write(output / "substitution.json", {
        name: dict(Counter(m for m, _, _ in pairs)) for name, pairs in (
            ("added", after - before), ("removed", before - after),
            ("gained", (after - before) & truth), ("lost", (before - after) & truth))})
    result.update(baseline_matched=len(current & truth), baseline_missed=len(truth - current))
    unmatched = {(m, c) for m, _, c in truth} - {(m, c) for m, _, c in current & truth}
    for rule, pairs in branches.items():
        if rule == "visual":
            result["before_visual"] = len(current & truth)
            result["before_visual_recovered"] = len(unmatched & {(m, c) for m, _, c in current & truth})
        novel = pairs - current
        hits = novel & truth
        result[rule + "_standalone"] = len(pairs & truth)
        result[rule + "_proposals"] = len(novel)
        result[rule + "_hits"] = len(hits)
        result[rule + "_unsupported"] = len(novel - truth)
        result[rule + "_contains_first"] = sum(first_choice[m, k] == c for m, k, c in hits)
        current.update(novel)
    result["matched"] = len(current & truth)
    result["recovered_mode_chars"] = len(unmatched & {(m, c) for m, _, c in current & truth})
    han = runpy.run_path(str(here / "han.py"))["HAN"]
    reachability = runpy.run_path(str(here / "reachability.py"))
    # The separate subset control can lose assignments. Count both directions
    # against the reference, without weakening the protected path below.
    kept = evaluation["pairs"](evidence)
    rejected = evaluation["pairs"](propagation) - kept
    if len(rejected) != result["evidence_removed"]:
        raise ValueError("incomplete evidence partition")
    result["evidence_rejected_correct"] = len(rejected & truth)
    result["evidence_rejected_wrong"] = len(rejected - truth)
    controls = {}
    for label, table in (("propagation", propagation), ("evidence", evidence), ("menus", menus)):
        comparison = reachability["compare"](reference, table, reference,
                                             truth - evaluation["pairs"](table), han.fullmatch)
        for platform in ("windows", "android"):
            for kind in ("lost", "added"):
                result[f"{label}_{platform}_vs_reference_{kind}"] = comparison[platform][kind]
        controls[label] = comparison
    delta = reachability["compare"](propagation, menus, reference,
                                    truth - evaluation["pairs"](menus), han.fullmatch)
    for platform in ("windows", "android"):
        for kind in ("lost", "added"):
            result[f"menus_{platform}_{kind}"] = delta[platform][kind]
    prior_paths, menu_paths = continuations(propagation), continuations(menus)
    result["menus_new_prefixes"] = len(menu_paths.keys() - prior_paths.keys())
    result["menus_changed_prefixes"] = sum(menu_paths[k] != v for k, v in prior_paths.items())
    write(output / "menu-reachability.json", delta)
    write(output / "evidence-reachability.json", controls)
    audit = reachability["compare"](filled, transferred, reference, truth - transfer, han.fullmatch)
    audit["converted_unresolved"] = reachability["partition"](reference, truth - combined, han.fullmatch)
    gap = runpy.run_path(str(here / "gap_audit.py"))
    def han_pairs(table):
        return {(m, c, k) for m, k, c in evaluation["pairs"](table) if han.fullmatch(c)}
    shipped = han_pairs(reference)
    primary_report = {}
    for name, table in singles.items():
        pairs = han_pairs(table)
        report = primary_report[name] = gap["han_fidelity"](pairs, pairs, shipped)
        for key in ("primary_match", "single_primary"):
            result[f"{name}_tw_{key}"] = report["TRADITIONAL"][key]
    write(output / "primary-coverage.json", primary_report)
    # Explain changes in the completion step by its evidence, never by the
    # expected spelling. Do not export individual characters or their keys.
    before, after = ({(m, c): k for m, k, c in evaluation["pairs"](singles[name])}
                     for name in ("initial", "completed"))
    reasons = defaultdict(Counter)
    prior_by_source = defaultdict(dict)
    direct = (tmp / "rules-first/primary.txt").read_text(encoding="ascii").splitlines()[::4]
    for (mode, char, _, form, _), features_row in zip(scope, direct, strict=True):
        old_key, new_key = before.get((mode, char)), after.get((mode, char))
        if old_key == new_key:
            continue
        point, roots, whole, part, stroke, frame = features_row.split()
        if int(point) != ord(form) or len(roots) > 2:
            raise ValueError("completion changed an unrelated root sequence")
        source = "frame" if frame != "0" else "invalid_z" if "z" in (whole, part) else "fallback"
        if old_key:
            prior_by_source[source][mode, char] = old_key
        reasons[source].update(changed=1, gained=int((mode, new_key, char) in truth),
                               lost=int((mode, old_key, char) in truth), abstained=int(not new_key))
    if (sum(r["gained"] for r in reasons.values()) != estimates["completed"]["new_hits"] or
            sum(r["lost"] for r in reasons.values()) != estimates["completed"]["lost_hits"]):
        raise ValueError("unaccounted primary change")
    write(output / "completion-deltas.json", reasons)
    replacements, attributed = {}, {}
    origins = (tmp / "rules-first/root-origin.tsv").read_text(encoding="ascii").splitlines()
    rows_by_form = {(m, c): row.split("\t")[:-1] for (m, c, *_), row in zip(scope, origins, strict=True)}
    baseline_keys = {(m, c): k for m, k, c in main}
    for name in ("completed", "canonical", *ROOT_TRIALS):
        revised = {(m, c): k for m, k, c in evaluation["pairs"](singles[name])}
        by_source = replacements[name] = {}
        baselines = {**prior_by_source, "total": before}
        if name in ROOT_TRIALS:
            baselines = {"total": baseline_keys}
            column = ROOT_TRIALS.index(name)
            labels = {item: row[column] for item, row in rows_by_form.items()}
            groups = attributed[name] = gap["by_origin"](baseline_keys, revised, truth, labels)
            for field, total in (("gained", "new_hits"), ("lost", "lost_hits")):
                if sum(row[field] for row in groups.values()) != estimates[name][total]:
                    raise ValueError("unaccounted root decision")
        for group, former in baselines.items():
            counts = gap["replacement_status"](former, revised, truth, priority_source)
            if counts["lost"] != counts["preserved"]:
                raise ValueError("primary change lost a prior compatibility reading")
            by_source[group] = counts
        result.update({name + "_replaced_" + k: v for k, v in by_source["total"].items()})
    write(output / "primary-replacements.json", replacements)
    write(output / "root-origins.json", attributed)
    # Separate gains over the three-path control from gains beyond the entire
    # independent B20 union. Never infer a rule from a reference spelling.
    all_four = {p for p in truth if len(p[1]) == 4 and han.fullmatch(p[2])}
    coverage = gap["recovery"](with_largest, {"visible": after_four - with_largest}, truth, han.fullmatch)
    coverage["kept"] = gap["recovery"](with_largest,
        {"raw": before_four - with_largest, "spare": retained - before_four - with_largest},
        truth, han.fullmatch)
    for step in ("raw", "spare"):
        for metric in ("proposed", "matched", "recovered", "new_han"):
            result["four_key_" + step + "_" + metric] = coverage["kept"][step][metric]
    coverage["four_key_han"] = {name: len(pairs & all_four) for name, pairs in (
        ("reference", truth), ("raw", before_four), ("visible", after_four),
        ("gained", after_four - before_four), ("lost", before_four - after_four),
        ("existing", with_largest), ("combined", with_largest | after_four),
        ("retained", retained), ("retained_combined", with_largest | retained))}
    result.update({"visible_han_" + k: v for k, v in coverage["four_key_han"].items()})
    if (len((with_four - with_largest) & truth) !=
            result["four_key_raw_matched"] + result["four_key_spare_matched"]):
        raise ValueError("four-key contributions overlap")
    result.update({"visible_union_" + k: coverage["visible"][k]
                   for k in ("proposed", "matched", "recovered", "new_han")})
    write(output / "visible-coverage.json", coverage)
    report = gap["recovery"](with_largest, variants, truth, han.fullmatch)
    for name in RADICALS:
        for field in ("proposed", "matched", "recovered", "new_han"):
            result[name + "_" + field] = report[name][field]
    result["radicals_remaining"] = report["remaining"]
    result["radicals_unseen"] = report["unseen_after"]
    report["controls"] = reachability["compare"](largest, radicals, reference,
                                                  truth - (with_largest | extra), han.fullmatch)
    if reachability["assists"](largest) != reachability["assists"](paths_control):
        raise ValueError("protected radical paths changed a selection")
    write(output / "radical-recovery.json", report)
    for name in PRIMARY_TRIALS:
        result[name + "_beyond_source"] = len((evaluation["pairs"](singles[name]) - priority_source) & truth)
    for stage, all_pairs in (("spelling", final), ("contextual", resolved), ("localized", local),
                             ("components", reused), ("propagation", propagated), ("glyphs", with_glyphs),
                             ("largest", with_largest), ("four_key", with_four), ("priority_source", priority_source)):
        missing = gap["summarize"](all_pairs, truth - all_pairs, han.fullmatch)
        write(output / (stage + "-audit.json"), missing)
        result[stage + "_unresolved"] = missing["total"]
    prior = reachability["assists"](filled)
    for stage, groups in (("paths", paths), ("converted", converted), ("spelling", spelling),
                          ("contextual", contextual), ("localized", localized), ("components", components),
                          ("propagation", propagation), ("glyphs", glyphs), ("largest", largest)):
        following = reachability["assists"](groups)
        for key, old_keys, new_keys in zip(("windows", "android"), prior, following, strict=True):
            audit[key][stage + "_lost"] = len(old_keys - new_keys)
            audit[key][stage + "_added"] = len(new_keys - old_keys)
            result[key + "_" + stage + "_lost"] = len(old_keys - new_keys)
            if stage in SINGLE_KEY_STAGES:
                result[key + "_" + stage + "_added"] = len(new_keys - old_keys)
            if not old_keys <= new_keys:
                raise ValueError("lost a prior selection")
        prior = following
    write(output / "reachability.json", audit)
    result.update({key + "_assists_lost": audit[key]["lost"] for key in ("windows", "android")})
    for label, pairs in (("rules", current), ("integrated", integrated), ("projected", projected_pairs),
                         ("nested", nested), ("regional", regional), ("transfer", transfer),
                         ("converted", combined), ("spelling", final), ("contextual", resolved), ("localized", local),
                         ("components", reused), ("propagation", propagated), ("glyphs", with_glyphs),
                         ("largest", with_largest), ("four_key", with_four), ("priority_source", priority_source)):
        gaps = previous["gap_counts"](first / "scope.tsv", pairs, truth, han)
        if sum(gaps.values()) + len(pairs & truth) != len(truth):
            raise ValueError("unaccounted reference pairs")
        write(output / (label + "-gaps.json"), gaps)
    # A single existing code is an unambiguous target, regardless of length.
    # Multiple codes do not identify which one is primary. Count by mode.
    expected = Counter((m, c) for m, _, c in truth if han.fullmatch(c))
    only = {key for key, n in expected.items() if n == 1}
    multi = expected.keys() - only
    result["only_code_targets"] = len(only)
    result["multi_code_targets"] = len(multi)
    for prefix, proposals in (("", integrated), ("projected_", projected_pairs), ("nested_", nested),
                              ("regional_", regional), ("transfer_", transfer), ("converted_", combined),
                              ("spelling_", final), ("contextual_", resolved), ("localized_", local),
                              ("components_", reused), ("propagation_", propagated), ("glyphs_", with_glyphs),
                              ("largest_", with_largest), ("four_key_", with_four), ("priority_source_", priority_source)):
        found = evaluation["chars"](proposals & truth)
        result[prefix + "only_code_misses"] = len(only - found)
        result[prefix + "multi_code_misses"] = len(multi - found)
    return result
