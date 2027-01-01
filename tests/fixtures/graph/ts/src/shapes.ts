export interface Shape {
  area(): number;
}

export class Circle implements Shape {
  constructor(private r: number) {}
  area(): number {
    return Math.PI * square(this.r);
  }
}

export function square(x: number): number {
  return x * x;
}
