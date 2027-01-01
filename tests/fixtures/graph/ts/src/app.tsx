import { Circle, square } from './shapes';

export function Badge(props: { n: number }) {
  return <span>{square(props.n)}</span>;
}

export function App() {
  const c = new Circle(2);
  return <Badge n={c.area()} />;
}
