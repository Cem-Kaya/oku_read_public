"""Reference-based OCR metrics. Results contain counts and rates, never strings from the page."""
from collections import Counter
import unicodedata


def normalize(text):
    return ' '.join(unicodedata.normalize('NFC', text).split())


def tokens(text):
    # Combining marks stay with the base letter, including after case folding.
    result, word = [], []
    for ch in unicodedata.normalize('NFKC', text).casefold():
        if ch.isalnum() or (word and unicodedata.category(ch).startswith('M')):
            word.append(ch)
        elif word:
            result.append(''.join(word))
            word.clear()
    if word:
        result.append(''.join(word))
    return result


def distance(a, b, *, substitutions=True):
    """Levenshtein distance, or insert/delete distance for exact subsequences."""
    if a == b:
        return 0
    if len(a) < len(b):
        a, b = b, a
    if not b:
        return len(a)
    # Work on a whole column of the dynamic-programming matrix at a
    # time. Python integers span as many machine words as the shorter
    # sequence needs. The existing page budget still applies.
    matches = {}
    for j, item in enumerate(b):
        matches[item] = matches.get(item, 0) | (1 << j)
    if not substitutions:
        # Set bits mark where the longest common subsequence grows.
        increases = 0
        for item in a:
            candidates = increases | matches.get(item, 0)
            increases = candidates & ~(candidates - ((increases << 1) | 1))
        return len(a) + len(b) - 2 * increases.bit_count()

    # Myers' bit-vector edit distance. Positive and negative carry the
    # vertical differences. The final bit updates the last cell's cost.
    result = len(b)
    last = 1 << (len(b) - 1)
    mask = (last << 1) - 1
    positive, negative = mask, 0
    for item in a:
        equal = matches.get(item, 0)
        vertical = equal | negative
        horizontal = (((equal & positive) + positive) ^ positive) | equal
        plus = negative | ~(horizontal | positive)
        minus = positive & horizontal
        result += bool(plus & last) - bool(minus & last)
        plus = (plus << 1) | 1
        positive = ((minus << 1) | ~(vertical | plus)) & mask
        negative = vertical & plus
    return result


def contiguous_count(phrases, words):
    """Do not credit a single occurrence to two titles or cards."""
    intact = 0
    remaining = words.copy()
    for phrase in sorted(phrases, key=len, reverse=True):
        n = len(phrase)
        for i in range(len(remaining) - n + 1):
            if remaining[i:i + n] == phrase:
                remaining[i:i + n] = [None] * n
                intact += 1
                break
    return intact


def score(reference, document, *, browser=False, panels=(), long_word='', literal_labels=False):
    """Match occurrence counts first so omissions and repeats do not masquerade as reordering."""
    expected, actual = normalize(reference), normalize(document)
    if len(expected) * len(actual) > 32 * 1024 * 1024:
        raise ValueError('Page exceeds the scoring work bound')
    a, b = tokens(expected), tokens(actual)
    wanted, found = Counter(a), Counter(b)
    matched = (wanted & found).total()
    surplus = found - wanted
    duplicates = sum(n for token, n in surplus.items() if token in wanted)
    ordered = (len(a) + len(b) - distance(a, b, substitutions=False)) // 2
    # Browser titles are separate from total word coverage. Count a title only
    # when all its words occur consecutively in the document, in order.
    titles = [t for line in reference.splitlines() if (t := tokens(line))] if browser else []
    blocks = [t for line in panels if (t := tokens(line))]
    # A heading can survive even when the entire payload between two labels disappears.
    # Count literal copies separately from the usual punctuation-insensitive word score.
    targets = {}
    if literal_labels:
        labels = [normalize(line).split() for line in reference.splitlines() if line.strip()]
        targets.update(labels=len(labels), exact_labels=contiguous_count(labels, actual.split()))
    if long_word:
        if expected.split().count(long_word) != 1 or not tokens(long_word):
            raise ValueError('Expected one unbroken reference target')
        copies = actual.split().count(long_word)
        targets.update(long_words=1, exact_long_words=int(copies == 1),
                       unmatched_long_words=int(found.keys().isdisjoint(tokens(long_word))),
                       repeated_long_words=int(copies > 1))
    # A word occurrence has no meaningful true-negative universe. Use
    # whole text-free images for the false-positive rate, including any
    # punctuation-only output that the word tokenizer would otherwise drop.
    return dict(cases=1, reference_words=len(a), output_words=len(b), matched=matched,
                missing=len(a) - matched, duplicates=duplicates, unexpected=surplus.total() - duplicates,
                misplaced=matched - ordered, word_edits=distance(a, b),
                reference_characters=len(expected), character_edits=distance(expected, actual),
                exact_words=int(a == b), exact_text=int(expected == actual),
                positive_pages=int(bool(expected)), exact_positive=int(bool(expected) and expected == actual),
                negative_pages=int(not expected), false_positive_pages=int(not expected and bool(actual)),
                false_negative_pages=int(bool(expected) and not actual),
                missed_pages=int(bool(a) and not b), titles=len(titles), intact_titles=contiguous_count(titles, b),
                panels=len(blocks), intact_panels=contiguous_count(blocks, b), **targets)


def rates(counts):
    def ratio(n, d):
        return round(n / d, 8) if d else None
    tp, fp, fn = counts['matched'], counts['duplicates'] + counts['unexpected'], counts['missing']
    pos, neg = counts['positive_pages'], counts['negative_pages']
    fp_pages, fn_pages = counts['false_positive_pages'], counts['false_negative_pages']
    return dict(counts,
                true_positives=tp, false_positives=fp, false_negatives=fn,
                recall=ratio(tp, tp + fn), precision=ratio(tp, tp + fp),
                f1=ratio(2 * tp, 2 * tp + fp + fn),
                false_discovery_rate=ratio(fp, tp + fp),
                word_sequence_accuracy=ratio(counts['exact_words'], counts['cases']),
                exact_text_accuracy=ratio(counts['exact_text'], counts['cases']),
                positive_text_accuracy=ratio(counts['exact_positive'], pos),
                true_positive_pages=pos - fn_pages, true_negative_pages=neg - fp_pages,
                page_false_positive_rate=ratio(fp_pages, neg), page_false_negative_rate=ratio(fn_pages, pos),
                page_presence_accuracy=ratio(pos + neg - fp_pages - fn_pages, pos + neg),
                wer=ratio(counts['word_edits'], counts['reference_words']),
                cer=ratio(counts['character_edits'], counts['reference_characters']),
                order_retained=ratio(counts['matched'] - counts['misplaced'], counts['matched']),
                title_recall=ratio(counts['intact_titles'], counts['titles']),
                panel_recall=ratio(counts['intact_panels'], counts['panels']))


def label_changes(cases, documents):
    """Count OCR changes between successive one-word additions. Retain no text."""
    changes = []
    previous = None
    for case, document in zip(cases, documents, strict=True):
        expected, actual = tokens(case.reference), tokens(document)
        if previous and previous.group == case.group:
            if not expected or expected[:-1] != prior_reference or expected[-1] in prior_reference:
                raise ValueError('Expected one new label after the existing reference')
            before, after = Counter(prior_words), Counter(actual)
            prior_truth = Counter(prior_reference)
            lost_matches = ((before & prior_truth) - after).total()
            recovered = ((after & prior_truth) - before).total()
            added = after - before
            new = int(added[expected[-1]] > 0)
            # Preserve multiplicity. Reordering can change even with identical counts.
            common = (before & after).total()
            ordered = (len(prior_words) + len(actual) - distance(prior_words, actual, substitutions=False)) // 2
            changes.append(dict(before=previous.name, after=case.name, new_matched=new,
                                lost=(before - after).total(), extra=added.total() - new, misplaced=common - ordered,
                                lost_matches=lost_matches, recovered=recovered))
        previous, prior_reference, prior_words = case, expected, actual
    return changes


def summarize(rows):
    """Pool counts before dividing. Blank controls still contribute insertions."""
    if not rows:
        raise ValueError('No cases to summarize')
    def total(group=None):
        counts = Counter()
        for row in rows:
            if group is None or row['group'] == group:
                counts.update(row['counts'])
        return rates(counts)
    return dict(overall=total(), by_group={group: total(group) for group in sorted({r['group'] for r in rows})},
                cases=rows)
