"""Cone-of-influence mutant reasoning: name matching and judging, without tools."""

import unittest

from countertrace.checks import cone

OLD = ("mutate -mode inv -module fifo -cell $eq$golden.v:27$28 -port Y -portbit 0 -wire empty -wirebit 0 "
       "-src golden.v:15.29-15.34 -src golden.v:27.21-27.31\n"
       "mutate -mode const0 -module fifo -cell $procdff$98 -port Q -portbit 0 -src golden.v:30.5-50.8\n"
       "\n"
       "mutate -mode cnot1 -module fifo -cell $memrd$\\mem$golden.v:41$41 -port DATA -portbit 5 -ctrlbit 1 -src golden.v:41.25-41.28\n")

NEW_CELLS = {
    "$golden.v:27$eq$28": {"type": "$logic_not", "attributes": {"src": "golden.v:27.21-27.31"}},
    "$procdff$98": {"type": "$dff", "attributes": {"src": "golden.v:30.5-50.8"}},
    "$golden.v:41$memrd$41$\\mem": {"type": "$memrd_v2", "attributes": {"src": "golden.v:41.25-41.28"}},
    "$golden.v:28$eq$29": {"type": "$eq", "attributes": {}},
}


class MutationLinesTest(unittest.TestCase):
    def test_lines_are_numbered_the_way_the_verifier_numbers_solver_runs(self):
        mutations = cone.parse_mutations(OLD)
        self.assertEqual([m.index for m in mutations], [1, 2, 3])
        self.assertEqual(mutations[0].cell, "$eq$golden.v:27$28")
        self.assertEqual((mutations[0].port, mutations[0].portbit), ("Y", 0))
        self.assertEqual(mutations[0].sources, ("golden.v:15.29-15.34", "golden.v:27.21-27.31"))
        with self.assertRaises(ValueError):
            cone.parse_mutations("delete fifo\n")

    def test_names_match_across_yosys_naming_schemes(self):
        self.assertEqual(cone.cell_key("$add$golden.v:38$40"), cone.cell_key("$golden.v:38$add$40"))
        self.assertEqual(cone.cell_key("$memrd$\\mem$golden.v:41$41"), cone.cell_key("$golden.v:41$memrd$41$\\mem"))
        self.assertEqual(cone.cell_key("$auto$proc_memwr.cc:45:proc_memwr$102"),
                         cone.cell_key("$auto$proc_memwr.cc:46:proc_memwr$102"))
        self.assertNotEqual(cone.cell_key("$procmux$65"), cone.cell_key("$procmux$65_CMP0"))
        self.assertNotEqual(cone.cell_key("$procmux$65"), cone.cell_key("$procmux$66"))

    def test_matching_is_unique_and_confirmed_by_source_location(self):
        mutations = cone.parse_mutations(OLD)
        self.assertEqual(cone.match_cells(mutations, NEW_CELLS),
                         {1: "$golden.v:27$eq$28", 2: "$procdff$98", 3: "$golden.v:41$memrd$41$\\mem"})
        moved = {**NEW_CELLS, "$procdff$98": {"type": "$dff", "attributes": {"src": "golden.v:60.1-70.4"}}}
        self.assertIsNone(cone.match_cells(mutations, moved)[2], "a different source location is a different cell")
        twins = {**NEW_CELLS, "$98$procdff": {"type": "$dff"}}
        self.assertIsNone(cone.match_cells(mutations, twins)[2], "an ambiguous key is not a match")
        self.assertIsNone(cone.match_cells(mutations, {})[1])

    def test_property_cells_keep_assertions_and_assumptions_only(self):
        cells = {"p_full": {"type": "$check", "parameters": {"FLAVOR": "assert"}},
                 "r_full": {"type": "$check", "parameters": {"FLAVOR": "cover"}},
                 "a": {"type": "$check", "parameters": {"FLAVOR": "assume"}},
                 "old": {"type": "$assert"}, "gate": {"type": "$and"}}
        self.assertEqual(cone.property_cells(cells), {"p_full": "assert", "a": "assume", "old": "assert"})


class JudgeTest(unittest.TestCase):
    def test_outcome_follows_the_gate(self):
        self.assertEqual(cone.outcome("FAIL", "FAIL"), "killed")
        self.assertEqual(cone.outcome("PASS", "PASS"), "equivalent")
        self.assertEqual(cone.outcome("PASS", "FAIL"), "survived")
        for props, equiv in ((None, "FAIL"), ("ERROR", "FAIL"), ("FAIL", None), ("FAIL", "PASS"), ("TIMEOUT", "FAIL")):
            self.assertEqual(cone.outcome(props, equiv), "unresolved")

    def setUp(self):
        self.mutations = cone.parse_mutations(OLD)
        self.cells = {1: "flag_cell", 2: "count_cell", 3: "data_cell"}
        self.per_property = {"flags": {"flag_cell", "count_cell"}, "data": {"data_cell", "count_cell"},
                             "(assume) reset": set()}

    def judge(self, reachable, outcomes, failed):
        return cone.judge(self.mutations, self.cells, reachable, self.per_property, outcomes, failed)

    def test_agreement_counts_predictions_by_recorded_outcome(self):
        result = self.judge({"flag_cell", "count_cell"}, {1: "killed", 2: "killed", 3: "survived"},
                            {1: ["flags"], 2: ["flags", "data"]})
        self.assertEqual(result["contradictions"], [])
        self.assertEqual((result["predicted_unkillable"], result["predicted_and_survived"]), (1, 1))
        self.assertEqual(result["kill_checks"], 3)
        self.assertEqual(result["sole_observer"], {"flags": 1, "data": 1})
        self.assertEqual([row["outside_every_cone"] for row in result["rows"]], [False, False, True])

    def test_a_recorded_kill_outside_the_cones_is_a_contradiction(self):
        result = self.judge({"flag_cell", "count_cell"}, {1: "killed", 2: "killed", 3: "killed"}, {})
        self.assertEqual(len(result["contradictions"]), 1)
        self.assertIn("mutant 3", result["contradictions"][0])

    def test_a_failure_of_a_property_that_cannot_see_the_cell_is_a_contradiction(self):
        everything = {"flag_cell", "count_cell", "data_cell"}
        result = self.judge(everything, {1: "killed", 2: "killed", 3: "killed"}, {3: ["flags"]})
        self.assertEqual(len(result["contradictions"]), 1)
        self.assertIn("flags", result["contradictions"][0])

    def test_unmatched_cells_are_never_predicted(self):
        self.cells[3] = None
        result = self.judge(set(), {1: "survived", 2: "survived", 3: "killed"}, {3: ["flags"]})
        self.assertEqual(result["predicted_unkillable"], 2)
        self.assertEqual(result["contradictions"], [])
        self.assertEqual(result["matched"], 2)


if __name__ == "__main__":
    unittest.main()
