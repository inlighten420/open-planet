# A census of the places where roads of different kinds merge, for the merge recipes (one fixed recipe per kind, the
# commonest first: docs and memory "junction recipes"). Reads the game's own built roads, as --dumproads writes them:
#   Open-Planet.exe --headless --fixed-fps 60 -- --lat=.. --lon=.. --dumproads=roads.json
#   python Tools/merge_census.py roads.json [more.json ...]
# Kinds counted:
#   width change      two roads carrying on into each other, their widths 0.3 m or more apart (eased by AddTapers)
#   dual ends in one  a dual carriageway built as one road ends and both its halves reach ONE junction within 40 m,
#                     a two-way road carrying on from it (the "funnel": 20 m of tarmac to 11 m in a few metres)
#   dual ends apart   the same end, but the halves go on as two separate one-way roads (a real parting)
#   dual end, other   the same end, anything else (a half ends, a roundabout, a third road at the join)
#   on-ramp / off-ramp, fork, slip lane: the junctions tagged so
#   one-way pair      a dual carriageway's two halves that were left as two roads (too short to build as one) come
#                     together into a two-way road: one arriving, one leaving, side by side
import json, math, sys, collections


def length(road):
    p = road['points']
    return sum(math.hypot((p[i + 1][0] - p[i][0]) * 111320.0, (p[i + 1][1] - p[i][1]) * 111320.0 * math.cos(math.radians(p[i][0])))
        for i in range(len(p) - 1))


def census(path):
    piece = json.load(open(path, encoding='utf-8'))['pieces'][0]
    roads = {r['id']: r for r in piece['roads']}
    nodes = {j['id']: j for j in piece['junctions']}
    count = collections.Counter()
    leg_lengths = []
    for j in piece['junctions']:
        here = [roads[e] for e in j['roads']]
        if j['place'] == 'dual_road_end':
            ends = []
            for leg in [r for r in here if r['oneway'] == 1]:
                total, cur, node = length(leg), leg, leg['to'] if leg['from'] == j['id'] else leg['from']
                for _ in range(8):
                    if len(nodes[node]['roads']) != 2:
                        break
                    cur = [roads[e] for e in nodes[node]['roads'] if e != cur['id']][0]
                    total += length(cur)
                    node = cur['to'] if cur['from'] == node else cur['from']
                ends.append((total, node))
            if len(ends) == 2 and ends[0][1] == ends[1][1] and max(e[0] for e in ends) < 40.0:
                far = [roads[e] for e in nodes[ends[0][1]]['roads']]
                two_way = [r for r in far if r['oneway'] == 0]
                if len(far) == 3 and len(two_way) == 1:
                    count['dual ends in one road'] += 1
                    leg_lengths.append(max(e[0] for e in ends))
                else:
                    count['dual end, other (join has %d roads)' % len(far)] += 1
            elif len(ends) == 2 and ends[0][1] != ends[1][1]:
                count['dual ends apart (two one-way roads go on)'] += 1
            else:
                count['dual end, other'] += 1
        elif j['place'] in ('on_ramp', 'off_ramp', 'fork', 'slip_lane'):
            count[j['place'].replace('_', ' ')] += 1
        elif len(here) == 2 and here[0]['id'] != here[1]['id'] and abs(here[0]['half'] - here[1]['half']) >= 0.3:
            count['width change (two roads carrying on)'] += 1
        elif len(here) == 3 and sum(r['oneway'] for r in here) == 2 and all(r['role'] != 'dual_road' for r in here):
            # (a real pair: one half arriving and the other leaving, side by side, within 45 degrees of each other; a
            # one-way street passing a side road has its two pieces pointing opposite ways and is no merge)
            pair = [r for r in here if r['oneway'] == 1]
            arriving = [r['to'] == j['id'] for r in pair]
            away = []
            for r in pair:
                p = r['points'] if r['from'] == j['id'] else r['points'][::-1]
                k = min(len(p) - 1, 3)
                away.append(math.atan2((p[k][0] - p[0][0]) * 111320.0, (p[k][1] - p[0][1]) * 111320.0 * math.cos(math.radians(p[0][0]))))
            between = abs((away[0] - away[1] + math.pi) % (2.0 * math.pi) - math.pi)
            if arriving[0] != arriving[1] and between < math.radians(45.0):
                count['one-way pair (left as two) into a two-way road'] += 1
    return count, leg_lengths, len(piece['roads'])


if __name__ == '__main__':
    for path in sys.argv[1:]:
        count, legs, roads = census(path)
        print('%s: %d roads' % (path, roads))
        for kind, n in count.most_common():
            print('  %5d  %s' % (n, kind))
        if legs:
            legs.sort()
            print('         (dual ends in one road: the squeeze is %.0f m long at the middle one, %.0f m the shortest, %.0f m the longest)' % (legs[len(legs) // 2], legs[0], legs[-1]))
