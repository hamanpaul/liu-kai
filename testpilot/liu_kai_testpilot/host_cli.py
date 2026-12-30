"""Plugin commands using the public SDK on hosts without POSIX SIGHUP."""
import click
from testpilot.api import get_orchestrator


def register(registrar, name):
    @click.command(name=name)
    @click.option("--case", "cases", multiple=True, help="Case ID. Repeat to select more cases.")
    @click.option("--repeat", type=click.IntRange(min=1))
    @click.pass_context
    def command(ctx, cases, repeat):
        """Run selected cases, including on native Windows."""
        result = get_orchestrator(ctx, name).run(name, list(cases) or None, repeat=repeat)
        click.echo(f"{name}: {result['overall']} ({result['status']})")
        for field in ("reason", "report_error", "artifact_dir"):
            if result.get(field):
                click.echo(f"{field} = {result[field]}")
        for row in result["results"]:
            if row["result"] == "Fail":
                comment = " ".join(row["comment"].split())
                click.echo(f"{row['case_id']}: {row['result_type']}: {comment}", err=True)
        if result["status"] != "ok" or not result["results"] or result["unfinished_case_ids"] or (
            "Incomplete" in result.get("round_counts", ())
        ):
            ctx.exit(3)
        ctx.exit(0 if result["overall"] == "PASS" else 1)

    registrar.add_command(command)
