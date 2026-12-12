class ReportFormatter:
    def __init__(self, title):
        self.title = title
        self.items = []

    def add_item(self, name, value):
        self.items.append((name, value))

    def render(self):
        lines = [f"# {self.title}"]
        for name, value in self.items:
            lines.append(f"- {name}: {value}")
        return "\n".join(lines)
